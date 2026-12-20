#include "http_server/connection.hpp"

#include "http_server/socket_ops.hpp"
#include "http_server/task_executor.hpp"

#include <algorithm>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace http_server
{
namespace
{

class SocketGuard
{
public:
    explicit SocketGuard(SOCKET socket)
        : socket_(socket)
    {
    }

    ~SocketGuard()
    {
        if (socket_ != INVALID_SOCKET)
        {
            closesocket(socket_);
        }
    }

    void release() noexcept
    {
        socket_ = INVALID_SOCKET;
    }

private:
    SOCKET socket_;
};

class AtomicFlagReset
{
public:
    explicit AtomicFlagReset(std::atomic_bool& flag)
        : flag_(flag)
    {
    }

    ~AtomicFlagReset()
    {
        if (armed_)
        {
            flag_.store(false, std::memory_order_release);
        }
    }

    void release() noexcept
    {
        armed_ = false;
    }

private:
    std::atomic_bool& flag_;
    bool armed_{true};
};

class BoolFlagReset
{
public:
    explicit BoolFlagReset(bool& flag)
        : flag_(flag)
    {
    }

    ~BoolFlagReset()
    {
        if (armed_)
        {
            flag_ = false;
        }
    }

    void release() noexcept
    {
        armed_ = false;
    }

private:
    bool& flag_;
    bool armed_{true};
};

std::int64_t steady_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string_view reason_phrase(HttpStatusCode status)
{
    switch (status)
    {
    case HttpStatusCode::InternalServerError:
        return "Internal Server Error";
    case HttpStatusCode::ServiceUnavailable:
        return "Service Unavailable";
    case HttpStatusCode::BadRequest:
        return "Bad Request";
    case HttpStatusCode::RequestTimeout:
        return "Request Timeout";
    case HttpStatusCode::PayloadTooLarge:
        return "Payload Too Large";
    case HttpStatusCode::ExpectationFailed:
        return "Expectation Failed";
    case HttpStatusCode::HeaderFieldsTooLarge:
        return "Request Header Fields Too Large";
    case HttpStatusCode::NotImplemented:
        return "Not Implemented";
    case HttpStatusCode::HttpVersionNotSupported:
        return "HTTP Version Not Supported";
    }
    return "Internal Server Error";
}

}

Connection::Connection(
    IoContext& io_context,
    SOCKET socket,
    RequestHandler request_handler,
    HttpParserLimits parser_limits,
    CloseHandler close_handler,
    RequestObserver request_observer,
    TaskExecutor* task_executor,
    ConnectionLimits connection_limits,
    StreamingHandler streaming_handler)
    : io_context_(io_context),
      socket_(socket),
      request_handler_(std::move(request_handler)),
      close_handler_(std::move(close_handler)),
      request_observer_(std::move(request_observer)),
      task_executor_(task_executor),
      connection_limits_(connection_limits),
      streaming_handler_(std::move(streaming_handler)),
      parser_(parser_limits),
      receive_buffer_(receive_buffer_limit, 16 * 1024),
      send_buffer_(send_buffer_limit, 4 * 1024)
{
    const auto now_ms = steady_now_ms();
    created_steady_ms_.store(now_ms, std::memory_order_release);
    last_activity_steady_ms_.store(now_ms, std::memory_order_release);
}

void Connection::set_remote_endpoint(std::string endpoint)
{
    std::lock_guard lock(endpoint_mutex_);
    remote_endpoint_ = std::move(endpoint);
}

Connection::Stats Connection::stats() const
{
    Stats result;
    {
        std::lock_guard lock(endpoint_mutex_);
        result.remote_endpoint = remote_endpoint_;
    }
    const auto created = created_steady_ms_.load(std::memory_order_acquire);
    if (created > 0)
    {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        result.age_ms = now_ms > created
            ? static_cast<std::uint64_t>(now_ms - created)
            : 0;
    }
    result.requests_served = requests_served_.load(std::memory_order_relaxed);
    result.bytes_received = bytes_received_.load(std::memory_order_relaxed);
    result.bytes_sent = bytes_sent_.load(std::memory_order_relaxed);
    return result;
}

std::uint64_t Connection::total_bytes_received() const noexcept
{
    return bytes_received_.load(std::memory_order_relaxed);
}

std::uint64_t Connection::total_bytes_sent() const noexcept
{
    return bytes_sent_.load(std::memory_order_relaxed);
}

bool Connection::is_expired(
    std::int64_t now_steady_ms,
    std::uint64_t idle_timeout_ms,
    std::uint64_t header_timeout_ms,
    std::uint64_t body_timeout_ms) const noexcept
{
    if (is_closed())
    {
        return false;
    }
    // Never time out a connection whose request handler is actively executing.
    if (in_flight_requests_.load(std::memory_order_acquire) > 0)
    {
        return false;
    }

    const auto phase = phase_.load(std::memory_order_acquire);
    const auto last_activity = last_activity_steady_ms_.load(std::memory_order_acquire);
    const auto idle_elapsed = now_steady_ms > last_activity
        ? static_cast<std::uint64_t>(now_steady_ms - last_activity)
        : 0;

    if (phase == ConnectionPhase::ReadingHeaders && header_timeout_ms > 0)
    {
        const auto started = request_started_steady_ms_.load(std::memory_order_acquire);
        const auto elapsed = (started > 0 && now_steady_ms > started)
            ? static_cast<std::uint64_t>(now_steady_ms - started)
            : idle_elapsed;
        if (elapsed >= header_timeout_ms)
        {
            return true;
        }
    }
    else if (phase == ConnectionPhase::ReadingBody && body_timeout_ms > 0)
    {
        if (idle_elapsed >= body_timeout_ms)
        {
            return true;
        }
    }
    else if (idle_timeout_ms > 0 && idle_elapsed >= idle_timeout_ms)
    {
        return true;
    }

    return false;
}

std::shared_ptr<Connection> Connection::create(
    IoContext& io_context,
    SOCKET socket,
    RequestHandler request_handler,
    HttpParserLimits parser_limits,
    CloseHandler close_handler,
    RequestObserver request_observer,
    TaskExecutor* task_executor,
    ConnectionLimits connection_limits,
    StreamingHandler streaming_handler)
{
    SocketGuard socket_guard(socket);
    if (socket == INVALID_SOCKET || !request_handler)
    {
        throw std::invalid_argument("Connection requires a valid socket and request handler.");
    }

    auto connection = std::shared_ptr<Connection>(
        new Connection(
            io_context,
            socket,
            std::move(request_handler),
            parser_limits,
            std::move(close_handler),
            std::move(request_observer),
            task_executor,
            connection_limits,
            std::move(streaming_handler)));
    socket_guard.release();

    if (const auto error = io_context.associate_socket(socket))
    {
        connection->close(error);
        throw std::system_error(error, "associate connection socket with IOCP");
    }
    return connection;
}

Connection::~Connection()
{
    close();
}

std::error_code Connection::start()
{
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return std::make_error_code(std::errc::operation_in_progress);
    }

    std::error_code error;
    try
    {
        error = start_receive();
    }
    catch (const std::bad_alloc&)
    {
        error = std::make_error_code(std::errc::not_enough_memory);
    }
    catch (...)
    {
        error = std::make_error_code(std::errc::io_error);
    }
    if (error)
    {
        close(error);
    }
    return error;
}

void Connection::close(std::error_code reason) noexcept
{
    {
        std::lock_guard lock(socket_mutex_);
        if (closed_.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }

        if (reason)
        {
            terminal_error_ = reason;
        }

        const SOCKET socket = std::exchange(socket_, INVALID_SOCKET);
        if (socket != INVALID_SOCKET)
        {
            CancelIoEx(reinterpret_cast<HANDLE>(socket), nullptr);
            // Graceful close: FIN after queued bytes instead of an RST that
            // can make the client discard a just-sent close-after-send
            // response when unread pipelined bytes sit in our recv buffer.
            shutdown(socket, SD_SEND);
            linger graceful{};
            graceful.l_onoff = TRUE;
            graceful.l_linger = 2;
            setsockopt(
                socket,
                SOL_SOCKET,
                SO_LINGER,
                reinterpret_cast<const char*>(&graceful),
                sizeof(graceful));
            if (closesocket(socket) == SOCKET_ERROR && !terminal_error_)
            {
                terminal_error_ = {WSAGetLastError(), std::system_category()};
            }
        }
    }
    output_cv_.notify_all();
    response_order_cv_.notify_all();
    if (close_handler_)
    {
        close_handler_(this);
    }
}

bool Connection::is_closed() const noexcept
{
    return closed_.load(std::memory_order_acquire);
}

std::error_code Connection::terminal_error() const
{
    std::lock_guard lock(socket_mutex_);
    return terminal_error_;
}

void Connection::on_completion(
    const IoOperation& operation,
    std::error_code error,
    DWORD bytes_transferred)
{
    std::lock_guard completion_lock(completion_mutex_);
    if (operation.type == IoOperationType::Receive)
    {
        receive_pending_.store(false, std::memory_order_release);
        if (is_closed())
        {
            return;
        }
        if (error)
        {
            close(error);
            return;
        }
        if (bytes_transferred == 0)
        {
            const auto result = parser_.finish();
            if (result.error)
            {
                std::uint64_t sequence = 0;
                {
                    std::lock_guard lock(response_order_mutex_);
                    sequence = next_request_seq_++;
                }
                if (const auto response_error = complete_ordered_response(
                        sequence,
                        make_error_response(*result.error),
                        true))
                {
                    close(response_error);
                    return;
                }
            }
            else
            {
                mark_close_after_send();
            }
            return;
        }

        bytes_received_.fetch_add(bytes_transferred, std::memory_order_relaxed);
        update_activity();
        receive_buffer_.commit_write(bytes_transferred);
        if (const auto processing_error = process_received_data())
        {
            close(processing_error);
            return;
        }
        return;
    }

    bool close_now = false;
    bool start_receiving = false;
    std::error_code completion_error = error;
    {
        std::lock_guard lock(output_mutex_);
        send_pending_ = false;
        if (is_closed())
        {
            return;
        }
        if (!completion_error && bytes_transferred == 0)
        {
            completion_error = std::make_error_code(std::errc::connection_reset);
        }
        if (!completion_error && bytes_transferred > send_buffer_.size())
        {
            completion_error = std::make_error_code(std::errc::io_error);
        }
        if (!completion_error)
        {
            bytes_sent_.fetch_add(bytes_transferred, std::memory_order_relaxed);
            update_activity();
            send_buffer_.consume(bytes_transferred);
            queued_output_bytes_ -= bytes_transferred;
            output_cv_.notify_all();
            completion_error = start_send_locked();
            if (!completion_error && !send_pending_ && send_buffer_.empty()
                && pending_output_.empty())
            {
                close_now = close_after_send_;
                start_receiving = !close_after_send_;
                if (start_receiving)
                {
                    phase_.store(ConnectionPhase::Idle, std::memory_order_release);
                }
            }
        }
    }

    if (completion_error)
    {
        close(completion_error);
    }
    else if (close_now)
    {
        close();
    }
    else if (start_receiving)
    {
        if (const auto receive_error = start_receive())
        {
            close(receive_error);
        }
    }
}

std::error_code Connection::start_receive()
{
    bool expected = false;
    if (!receive_pending_.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return {};
    }
    AtomicFlagReset pending_guard(receive_pending_);

    std::lock_guard lock(socket_mutex_);
    if (closed_.load(std::memory_order_acquire) || socket_ == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::operation_canceled);
    }
    if (!receive_buffer_.ensure_writable(1))
    {
        return std::make_error_code(std::errc::no_buffer_space);
    }

    const auto view = receive_buffer_.writable_wsabuf();
    if (view.len == 0)
    {
        return std::make_error_code(std::errc::no_buffer_space);
    }

    auto operation = std::make_unique<IoOperation>(
        shared_from_this(),
        IoOperationType::Receive,
        view);
    const auto error = io_context_.submit(socket_, std::move(operation));
    if (!error)
    {
        pending_guard.release();
    }
    return error;
}

std::error_code Connection::start_send_locked()
{
    if (send_pending_)
    {
        return {};
    }
    if (send_buffer_.empty())
    {
        if (const auto error = fill_send_buffer_locked())
        {
            return error;
        }
    }
    if (send_buffer_.empty())
    {
        return {};
    }

    std::lock_guard socket_lock(socket_mutex_);
    if (closed_.load(std::memory_order_acquire) || socket_ == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::operation_canceled);
    }

    auto operation = std::make_unique<IoOperation>(
        shared_from_this(),
        IoOperationType::Send,
        send_buffer_.readable_wsabuf());
    send_pending_ = true;
    BoolFlagReset pending_guard(send_pending_);
    const auto error = io_context_.submit(socket_, std::move(operation));
    if (!error)
    {
        pending_guard.release();
    }
    return error;
}

std::error_code Connection::queue_response(std::string_view response, bool close_after_send)
{
    if (response.empty())
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    std::lock_guard lock(output_mutex_);
    if (is_closed())
    {
        return std::make_error_code(std::errc::operation_canceled);
    }
    if (close_after_send)
    {
        close_after_send_ = true;
    }
    if (response.size() > connection_limits_.max_queued_output_bytes - queued_output_bytes_)
    {
        return std::make_error_code(std::errc::no_buffer_space);
    }

    pending_output_.emplace_back(response);
    queued_output_bytes_ += response.size();
    phase_.store(ConnectionPhase::Writing, std::memory_order_release);
    return start_send_locked();
}

std::error_code Connection::wait_for_output_capacity(std::size_t needed_bytes, std::stop_token token)
{
    if (needed_bytes > connection_limits_.max_queued_output_bytes)
    {
        return std::make_error_code(std::errc::message_size);
    }

    std::unique_lock lock(output_mutex_);
    while (queued_output_bytes_ + needed_bytes > connection_limits_.max_queued_output_bytes)
    {
        if (is_closed() || token.stop_requested())
        {
            return std::make_error_code(std::errc::operation_canceled);
        }
        output_cv_.wait_for(lock, std::chrono::milliseconds(25));
    }
    if (is_closed() || token.stop_requested())
    {
        return std::make_error_code(std::errc::operation_canceled);
    }
    return {};
}

std::error_code Connection::wait_for_response_turn(std::uint64_t sequence, std::stop_token token)
{
    std::unique_lock lock(response_order_mutex_);
    while (next_response_seq_ != sequence)
    {
        if (is_closed() || close_scheduled_ || token.stop_requested())
        {
            return std::make_error_code(std::errc::operation_canceled);
        }
        response_order_cv_.wait_for(lock, std::chrono::milliseconds(25));
    }
    if (is_closed() || close_scheduled_ || token.stop_requested())
    {
        return std::make_error_code(std::errc::operation_canceled);
    }
    return {};
}

void Connection::advance_after_stream(std::uint64_t sequence, bool close_after_stream)
{
    std::vector<OrderedResponse> ready;
    {
        std::lock_guard lock(response_order_mutex_);
        if (sequence == next_response_seq_)
        {
            ++next_response_seq_;
        }
        if (close_after_stream)
        {
            close_scheduled_ = true;
            pending_responses_.clear();
        }
        else
        {
            while (!close_scheduled_)
            {
                const auto it = pending_responses_.find(next_response_seq_);
                if (it == pending_responses_.end())
                {
                    break;
                }
                const bool should_close = it->second.close_after_send;
                ready.push_back(std::move(it->second));
                pending_responses_.erase(it);
                ++next_response_seq_;
                if (should_close)
                {
                    close_scheduled_ = true;
                    pending_responses_.clear();
                    break;
                }
            }
        }
    }
    response_order_cv_.notify_all();
    for (const auto& item : ready)
    {
        if (const auto err = queue_response(item.payload, item.close_after_send))
        {
            close(err);
            return;
        }
        requests_served_.fetch_add(1, std::memory_order_relaxed);
    }
}

void Connection::update_activity() noexcept
{
    last_activity_steady_ms_.store(steady_now_ms(), std::memory_order_release);
}

void Connection::update_phase_from_parser() noexcept
{
    if (parser_.is_reading_body())
    {
        phase_.store(ConnectionPhase::ReadingBody, std::memory_order_release);
    }
    else if (parser_.is_in_request())
    {
        const auto prev = phase_.exchange(ConnectionPhase::ReadingHeaders, std::memory_order_acq_rel);
        if (prev != ConnectionPhase::ReadingHeaders)
        {
            request_started_steady_ms_.store(steady_now_ms(), std::memory_order_release);
        }
    }
    else if (in_flight_requests_.load(std::memory_order_acquire) == 0)
    {
        request_started_steady_ms_.store(0, std::memory_order_release);
        phase_.store(ConnectionPhase::Idle, std::memory_order_release);
    }
}

std::error_code Connection::complete_ordered_response(
    std::uint64_t sequence,
    std::string response,
    bool close_after_send)
{
    std::vector<OrderedResponse> ready;
    {
        std::lock_guard lock(response_order_mutex_);
        if (is_closed())
        {
            return std::make_error_code(std::errc::operation_canceled);
        }
        if (sequence < next_response_seq_)
        {
            return {};
        }
        pending_responses_.emplace(
            sequence,
            OrderedResponse{std::move(response), close_after_send});

        while (!close_scheduled_)
        {
            const auto it = pending_responses_.find(next_response_seq_);
            if (it == pending_responses_.end())
            {
                break;
            }
            const bool should_close = it->second.close_after_send;
            ready.push_back(std::move(it->second));
            pending_responses_.erase(it);
            ++next_response_seq_;
            if (should_close)
            {
                close_scheduled_ = true;
                pending_responses_.clear();
                break;
            }
        }
    }

    for (const auto& item : ready)
    {
        if (const auto error = queue_response(item.payload, item.close_after_send))
        {
            return error;
        }
        requests_served_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!ready.empty())
    {
        response_order_cv_.notify_all();
    }
    return {};
}

std::error_code Connection::execute_request_inline(
    const HttpRequest& request,
    std::uint64_t sequence)
{
    in_flight_requests_.fetch_add(1, std::memory_order_acq_rel);
    const auto started = std::chrono::steady_clock::now();
    std::string response;
    bool handler_failed = false;
    try
    {
        response = request_handler_(request);
    }
    catch (const std::bad_alloc&)
    {
        in_flight_requests_.fetch_sub(1, std::memory_order_acq_rel);
        throw;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "HTTP request handler failed: " << exception.what() << '\n';
        response = make_error_response(HttpStatusCode::InternalServerError);
        handler_failed = true;
    }
    const auto duration_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count());
    in_flight_requests_.fetch_sub(1, std::memory_order_acq_rel);

    if (response.empty())
    {
        // An empty handler result would fail queue_response and drop the
        // connection silently; synthesize a 500 instead.
        response = make_error_response(HttpStatusCode::InternalServerError);
        handler_failed = true;
    }
    if (request_observer_)
    {
        request_observer_(request, response, duration_us);
    }
    const bool close_after_response = !request.keep_alive || handler_failed;
    return complete_ordered_response(sequence, std::move(response), close_after_response);
}

std::error_code Connection::submit_request_task(HttpRequest request, std::uint64_t sequence)
{
    const auto current_pending = in_flight_requests_.load(std::memory_order_acquire);
    if (current_pending >= connection_limits_.max_pending_requests)
    {
        auto busy = make_error_response(HttpStatusCode::ServiceUnavailable);
        if (request_observer_)
        {
            request_observer_(request, busy, 0);
        }
        static_cast<void>(complete_ordered_response(sequence, std::move(busy), true));
        return {};
    }

    in_flight_requests_.fetch_add(1, std::memory_order_acq_rel);
    auto self = shared_from_this();
    const bool submitted = task_executor_->try_submit_cancellable(
        [self, req = std::move(request), sequence](std::stop_token stop_token) mutable
        {
            struct FlightGuard
            {
                std::atomic<std::size_t>& counter;
                ~FlightGuard() { counter.fetch_sub(1, std::memory_order_acq_rel); }
            } flight_guard{self->in_flight_requests_};

            if (self->is_closed() || stop_token.stop_requested())
            {
                return;
            }

            if (self->streaming_handler_)
            {
                StreamingLimits stream_limits;
                stream_limits.max_buffered_bytes = self->connection_limits_.max_queued_output_bytes;
                ChunkedResponseWriter writer(
                    req.method,
                    req.keep_alive,
                    stop_token,
                    stream_limits,
                    [self](std::string_view chunk, bool close_after)
                    {
                        return self->queue_response(chunk, close_after);
                    },
                    [self](std::size_t needed, std::stop_token tok)
                    {
                        return self->wait_for_output_capacity(needed, tok);
                    },
                    [self](std::error_code reason)
                    {
                        self->close(reason);
                    },
                    [self]()
                    {
                        return self->is_closed();
                    });

                // Only stream once this request owns the head of the response sequence.
                if (const auto turn_err = self->wait_for_response_turn(sequence, stop_token))
                {
                    static_cast<void>(turn_err);
                    return;
                }

                const auto stream_start = std::chrono::steady_clock::now();
                bool handled_as_stream = false;
                try
                {
                    handled_as_stream = self->streaming_handler_(req, writer);
                }
                catch (const std::exception& exception)
                {
                    std::cerr << "HTTP streaming handler failed: " << exception.what() << '\n';
                    writer.fail();
                    handled_as_stream = true;
                }
                catch (...)
                {
                    std::cerr << "HTTP streaming handler threw an unknown exception.\n";
                    writer.fail();
                    handled_as_stream = true;
                }

                if (handled_as_stream)
                {
                    if (!writer.finished() && !writer.failed())
                    {
                        if (writer.head_sent())
                        {
                            static_cast<void>(writer.finish());
                        }
                        else
                        {
                            writer.fail();
                        }
                    }
                    const auto duration_us = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - stream_start).count());
                    if (self->request_observer_)
                    {
                        const std::string_view synthetic = writer.failed()
                            ? "HTTP/1.1 500 Internal Server Error\r\n"
                            : "HTTP/1.1 200 OK\r\n";
                        self->request_observer_(req, synthetic, duration_us);
                    }
                    self->requests_served_.fetch_add(1, std::memory_order_relaxed);
                    self->advance_after_stream(sequence, !req.keep_alive || writer.failed());
                    return;
                }
            }

            const auto started = std::chrono::steady_clock::now();
            std::string response;
            bool handler_failed = false;
            try
            {
                response = self->request_handler_(req);
            }
            catch (const std::exception& exception)
            {
                std::cerr << "HTTP request handler failed: " << exception.what() << '\n';
                response = make_error_response(HttpStatusCode::InternalServerError);
                handler_failed = true;
            }
            catch (...)
            {
                std::cerr << "HTTP request handler threw an unknown exception.\n";
                response = make_error_response(HttpStatusCode::InternalServerError);
                handler_failed = true;
            }
            const auto duration_us = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started).count());

            if (response.empty())
            {
                response = make_error_response(HttpStatusCode::InternalServerError);
                handler_failed = true;
            }
            if (self->request_observer_)
            {
                self->request_observer_(req, response, duration_us);
            }
            const bool close_after_response = !req.keep_alive || handler_failed;
            if (const auto err = self->complete_ordered_response(
                    sequence,
                    std::move(response),
                    close_after_response))
            {
                if (!self->is_closed())
                {
                    self->close(err);
                }
            }
        });

    if (!submitted)
    {
        in_flight_requests_.fetch_sub(1, std::memory_order_acq_rel);
        auto busy = make_error_response(HttpStatusCode::ServiceUnavailable);
        if (request_observer_)
        {
            request_observer_(request, busy, 0);
        }
        return complete_ordered_response(sequence, std::move(busy), true);
    }
    return {};
}

std::error_code Connection::process_received_data()
{
    const auto readable = receive_buffer_.readable();
    const std::string_view bytes(
        reinterpret_cast<const char*>(readable.data()),
        readable.size());
    auto result = parser_.feed(bytes);
    receive_buffer_.consume(readable.size());
    update_phase_from_parser();

    bool close_requested = false;
    for (auto& request : result.requests)
    {
        std::uint64_t sequence = 0;
        {
            std::lock_guard lock(response_order_mutex_);
            sequence = next_request_seq_++;
        }

        const bool client_close = !request.keep_alive;
        if (task_executor_ != nullptr)
        {
            if (const auto error = submit_request_task(std::move(request), sequence))
            {
                return error;
            }
        }
        else
        {
            if (const auto error = execute_request_inline(request, sequence))
            {
                return error;
            }
        }

        if (client_close)
        {
            close_requested = true;
            break;
        }
    }

    if (!close_requested && result.error)
    {
        std::uint64_t sequence = 0;
        {
            std::lock_guard lock(response_order_mutex_);
            sequence = next_request_seq_++;
        }
        if (const auto error = complete_ordered_response(
                sequence,
                make_error_response(*result.error),
                true))
        {
            return error;
        }
        return {};
    }
    if (close_requested)
    {
        return {};
    }
    return start_receive();
}

void Connection::mark_close_after_send() noexcept
{
    bool close_now = false;
    {
        std::lock_guard lock(output_mutex_);
        close_after_send_ = true;
        close_now = !send_pending_
            && send_buffer_.empty()
            && pending_output_.empty()
            && in_flight_requests_.load(std::memory_order_acquire) == 0;
    }
    if (close_now)
    {
        close();
    }
}

std::error_code Connection::fill_send_buffer_locked()
{
    while (!pending_output_.empty())
    {
        if (send_buffer_.writable().empty() && !send_buffer_.ensure_writable(1))
        {
            if (send_buffer_.empty())
            {
                return std::make_error_code(std::errc::no_buffer_space);
            }
            break;
        }

        auto& next = pending_output_.front();
        const auto remaining = std::string_view(next).substr(pending_output_offset_);
        const auto count = std::min(send_buffer_.writable().size(), remaining.size());
        if (!send_buffer_.append(remaining.substr(0, count)))
        {
            return std::make_error_code(std::errc::no_buffer_space);
        }

        pending_output_offset_ += count;
        if (pending_output_offset_ == next.size())
        {
            pending_output_.pop_front();
            pending_output_offset_ = 0;
        }
        if (!send_buffer_.writable().empty())
        {
            break;
        }
    }
    return {};
}

std::string Connection::make_error_response(HttpStatusCode status)
{
    return "HTTP/1.1 " + std::to_string(static_cast<unsigned int>(status))
        + " " + std::string(reason_phrase(status))
        + "\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
}

}
