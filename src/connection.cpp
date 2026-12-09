#include "http_server/connection.hpp"

#include "http_server/socket_ops.hpp"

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

std::string_view reason_phrase(HttpStatusCode status)
{
    switch (status)
    {
    case HttpStatusCode::InternalServerError:
        return "Internal Server Error";
    case HttpStatusCode::BadRequest:
        return "Bad Request";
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
    RequestObserver request_observer)
    : io_context_(io_context),
      socket_(socket),
      request_handler_(std::move(request_handler)),
      close_handler_(std::move(close_handler)),
      request_observer_(std::move(request_observer)),
      parser_(parser_limits),
      receive_buffer_(receive_buffer_limit, 16 * 1024),
      send_buffer_(send_buffer_limit, 4 * 1024)
{
    created_steady_ms_.store(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count(),
        std::memory_order_release);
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

std::shared_ptr<Connection> Connection::create(
    IoContext& io_context,
    SOCKET socket,
    RequestHandler request_handler,
    HttpParserLimits parser_limits,
    CloseHandler close_handler,
    RequestObserver request_observer)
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
            std::move(request_observer)));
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
                if (const auto response_error = queue_response(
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
            send_buffer_.consume(bytes_transferred);
            queued_output_bytes_ -= bytes_transferred;
            completion_error = start_send_locked();
            if (!completion_error && !send_pending_ && send_buffer_.empty()
                && pending_output_.empty())
            {
                close_now = close_after_send_;
                start_receiving = !close_after_send_;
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
    if (response.size() > max_queued_output_bytes - queued_output_bytes_)
    {
        return std::make_error_code(std::errc::no_buffer_space);
    }

    pending_output_.emplace_back(response);
    queued_output_bytes_ += response.size();
    return start_send_locked();
}

std::error_code Connection::process_received_data()
{
    const auto readable = receive_buffer_.readable();
    const std::string_view bytes(
        reinterpret_cast<const char*>(readable.data()),
        readable.size());
    auto result = parser_.feed(bytes);
    receive_buffer_.consume(readable.size());

    bool close_requested = false;
    for (const auto& request : result.requests)
    {
        std::string response;
        bool handler_failed = false;
        try
        {
            response = request_handler_(request);
        }
        catch (const std::bad_alloc&)
        {
            throw;
        }
        catch (const std::exception& exception)
        {
            std::cerr << "HTTP request handler failed: " << exception.what() << '\n';
            response = make_error_response(HttpStatusCode::InternalServerError);
            handler_failed = true;
        }
        if (response.empty())
        {
            // An empty handler result would fail queue_response and drop the
            // connection silently; synthesize a 500 instead.
            response = make_error_response(HttpStatusCode::InternalServerError);
            handler_failed = true;
        }
        if (request_observer_)
        {
            request_observer_(request, response);
        }
        const bool close_after_response = !request.keep_alive || handler_failed;
        if (const auto error = queue_response(response, close_after_response))
        {
            return error;
        }
        requests_served_.fetch_add(1, std::memory_order_relaxed);
        if (close_after_response)
        {
            close_requested = true;
            break;
        }
    }

    if (!close_requested && result.error)
    {
        if (const auto error = queue_response(make_error_response(*result.error), true))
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
        close_now = !send_pending_ && send_buffer_.empty() && pending_output_.empty();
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
