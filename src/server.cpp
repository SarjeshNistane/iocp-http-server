#include "http_server/server.hpp"

#include <algorithm>
#include <charconv>
#include <exception>
#include <iostream>
#include <new>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <ws2tcpip.h>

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

    SOCKET get() const noexcept
    {
        return socket_;
    }

    SOCKET release() noexcept
    {
        return std::exchange(socket_, INVALID_SOCKET);
    }

private:
    SOCKET socket_;
};

std::size_t default_worker_count()
{
    const auto count = std::thread::hardware_concurrency();
    const std::size_t base = count == 0 ? 4 : static_cast<std::size_t>(count);
    // Real-world headroom: 2x logical cores (clamped [4, 64]) so bursts and
    // transient handler pauses never starve queued IOCP completions.
    const std::size_t scaled = base * 2;
    return scaled < 4 ? 4 : (scaled > 64 ? 64 : scaled);
}

std::size_t default_app_worker_count()
{
    const auto count = std::thread::hardware_concurrency();
    const std::size_t base = count == 0 ? 4 : static_cast<std::size_t>(count);
    return base < 2 ? 2 : (base > 32 ? 32 : base);
}

std::uint64_t percentile_of_sorted(const std::vector<std::uint64_t>& sorted, double p) noexcept
{
    if (sorted.empty())
    {
        return 0;
    }
    const auto idx = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
    return sorted[std::min(idx, sorted.size() - 1)];
}

unsigned int response_status_code(std::string_view response) noexcept
{
    // Strictly "HTTP/x.y NNN " — exactly three digits followed by space/CR/LF/end.
    if (!response.starts_with("HTTP/"))
    {
        return 0;
    }
    const auto first_space = response.find(' ');
    if (first_space == std::string_view::npos)
    {
        return 0;
    }

    const auto code_start = first_space + 1;
    if (code_start + 3 > response.size())
    {
        return 0;
    }
    unsigned int status = 0;
    for (std::size_t i = 0; i < 3; ++i)
    {
        const char c = response[code_start + i];
        if (c < '0' || c > '9')
        {
            return 0;
        }
        status = status * 10 + static_cast<unsigned int>(c - '0');
    }
    if (code_start + 3 < response.size())
    {
        const char terminator = response[code_start + 3];
        if (terminator != ' ' && terminator != '\r' && terminator != '\n')
        {
            return 0;
        }
    }
    return status;
}

std::int64_t steady_time_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string_view method_name(HttpMethod method) noexcept
{
    switch (method)
    {
    case HttpMethod::Get:
        return "GET";
    case HttpMethod::Head:
        return "HEAD";
    case HttpMethod::Post:
        return "POST";
    }
    return "UNKNOWN";
}

std::int64_t unix_time_ms() noexcept
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

bool is_transient_accept_error(int error)
{
    // Resource-exhaustion and interrupted accepts are expected under load;
    // killing a healthy server for them (old behavior) is worse than retrying.
    return error == WSAECONNRESET
        || error == WSAECONNABORTED
        || error == WSAETIMEDOUT
        || error == WSAENOBUFS
        || error == WSAEMFILE
        || error == 10024 /* WSAENFILE, not defined by MinGW headers */
        || error == WSAEINTR
        || error == WSAEWOULDBLOCK;
}

}

Server::Server(ServerConfig config, Connection::RequestHandler request_handler)
    : config_(std::move(config)),
      request_handler_(std::move(request_handler))
{
    if (!request_handler_)
    {
        throw std::invalid_argument("Server requires a request handler.");
    }

    if (config_.worker_count == 0)
    {
        config_.worker_count = default_worker_count();
    }
    if (config_.app_worker_count == 0)
    {
        config_.app_worker_count = default_app_worker_count();
    }
    if (config_.accept_depth == 0)
    {
        // Pre-post 4x AcceptEx operations per worker (capped at 1024) so sudden
        // connection bursts are absorbed immediately without listen-backlog drops.
        const std::size_t depth = config_.worker_count * 4;
        config_.accept_depth = depth > 1024 ? 1024 : depth;
    }
    if (config_.worker_count == 0 || config_.accept_depth == 0)
    {
        throw std::invalid_argument("Server worker and accept counts must be positive.");
    }
    if (config_.worker_count > 256 || config_.accept_depth > 1024)
    {
        throw std::invalid_argument("Server worker/accept counts exceed sane bounds (256/1024).");
    }
    if (config_.app_worker_count > 256 || config_.app_queue_capacity == 0)
    {
        throw std::invalid_argument("Server app_worker_count/app_queue_capacity out of bounds.");
    }
    if (config_.max_connections == 0)
    {
        throw std::invalid_argument("Server max_connections must be positive.");
    }
    {
        IN_ADDR parsed{};
        if (InetPtonA(AF_INET, config_.bind_address.c_str(), &parsed) != 1)
        {
            throw std::invalid_argument(
                "Server bind_address must be an IPv4 literal, got: " + config_.bind_address);
        }
    }
    live_worker_count_.store(config_.worker_count, std::memory_order_release);

    shutdown_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (shutdown_event_ == nullptr)
    {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreateEvent for server shutdown");
    }
}

Server::~Server()
{
    const auto error = stop();
    if (error)
    {
        std::cerr << "HTTP server shutdown failed: " << error.message() << '\n';
        std::terminate();
    }
    if (shutdown_event_ != nullptr)
    {
        CloseHandle(shutdown_event_);
    }
}

std::error_code Server::start()
{
    {
        std::lock_guard lock(lifecycle_mutex_);
        if (started_ || stopped_)
        {
            return std::make_error_code(std::errc::operation_not_permitted);
        }
        started_ = true;
        start_steady_ms_.store(steady_time_ms(), std::memory_order_release);
        started_at_unix_ms_.store(unix_time_ms(), std::memory_order_release);
    }

    if (const auto error = open_listener())
    {
        static_cast<void>(stop());
        return error;
    }

    try
    {
        task_executor_ = std::make_unique<TaskExecutor>(
            config_.app_worker_count,
            config_.app_queue_capacity);
        workers_.reserve(config_.worker_count);
        for (std::size_t index = 0; index < config_.worker_count; ++index)
        {
            workers_.emplace_back([this]
            {
                worker_loop();
            });
        }
        if (config_.idle_timeout_ms > 0
            || config_.header_timeout_ms > 0
            || config_.body_timeout_ms > 0)
        {
            timeout_thread_ = std::thread([this] { timeout_loop(); });
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Could not start all server workers: " << exception.what() << '\n';
        static_cast<void>(stop());
        return std::make_error_code(std::errc::resource_unavailable_try_again);
    }

    for (std::size_t index = 0; index < config_.accept_depth; ++index)
    {
        if (const auto error = post_accept())
        {
            static_cast<void>(stop());
            return error;
        }
    }
    live_worker_count_.store(workers_.size(), std::memory_order_release);
    std::cout << "Listening on " << config_.bind_address << ':' << port()
              << " with " << workers_.size() << " IOCP workers and "
              << task_executor_->worker_count() << " app workers.\n";
    return {};
}

std::error_code Server::run()
{
    if (const auto error = start())
    {
        return error;
    }

    const DWORD wait_result = WaitForSingleObject(shutdown_event_, INFINITE);
    const std::error_code wait_error = wait_result == WAIT_OBJECT_0
        ? std::error_code{}
        : std::error_code(
            wait_result == WAIT_FAILED ? static_cast<int>(GetLastError()) : ERROR_INVALID_DATA,
            std::system_category());
    const auto stop_error = stop();
    return wait_error ? wait_error : stop_error;
}

std::error_code Server::stop()
{
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (stopped_)
    {
        return {};
    }

    request_stop();
    stopping_.store(true, std::memory_order_release);
    if (timeout_thread_.joinable())
    {
        timeout_thread_.join();
    }
    close_listener();

    std::unordered_map<Connection*, std::shared_ptr<Connection>> connections;
    {
        std::lock_guard lock(connections_mutex_);
        connections.swap(connections_);
    }
    for (const auto& entry : connections)
    {
        closed_bytes_received_.fetch_add(entry.second->total_bytes_received(), std::memory_order_relaxed);
        closed_bytes_sent_.fetch_add(entry.second->total_bytes_sent(), std::memory_order_relaxed);
        entry.second->close();
    }
    connections.clear();

    if (task_executor_)
    {
        task_executor_->stop(false, std::chrono::milliseconds(config_.shutdown_grace_ms));
    }

    while (io_context_.pending_operations() != 0)
    {
        Sleep(1);
    }

    std::error_code stop_error;
    if (!workers_.empty())
    {
        // Even if posting sentinels fails, always join: leaving joinable
        // threads behind makes the destructor call std::terminate().
        stop_error = io_context_.request_stop(workers_.size());
        for (auto& worker : workers_)
        {
            if (worker.joinable())
            {
                worker.join();
            }
        }
        workers_.clear();
        live_worker_count_.store(0, std::memory_order_release);
    }

    stopped_ = true;
    return stop_error;
}

void Server::request_stop() noexcept
{
    if (shutdown_event_ != nullptr)
    {
        SetEvent(shutdown_event_);
    }
}

void Server::set_streaming_handler(Connection::StreamingHandler handler)
{
    std::lock_guard lock(lifecycle_mutex_);
    if (started_)
    {
        throw std::logic_error("set_streaming_handler must be called before Server::start().");
    }
    streaming_handler_ = std::move(handler);
}

std::uint16_t Server::port() const noexcept
{
    return bound_port_.load(std::memory_order_acquire);
}

std::size_t Server::active_connection_count() const noexcept
{
    std::lock_guard lock(connections_mutex_);
    return connections_.size();
}

ServerMetricsSnapshot Server::metrics_snapshot() const
{
    ServerMetricsSnapshot snapshot;
    std::vector<std::uint64_t> samples_copy;
    {
        std::lock_guard lock(metrics_mutex_);
        snapshot = metrics_;
        if (latency_sample_count_ > 0)
        {
            samples_copy.assign(
                latency_samples_.begin(),
                latency_samples_.begin() + static_cast<std::ptrdiff_t>(latency_sample_count_));
        }
    }

    if (!samples_copy.empty())
    {
        std::uint64_t sum = 0;
        for (const auto sample : samples_copy)
        {
            sum += sample;
        }
        std::sort(samples_copy.begin(), samples_copy.end());
        snapshot.latency.sample_count = samples_copy.size();
        snapshot.latency.avg_us = sum / samples_copy.size();
        snapshot.latency.p50_us = percentile_of_sorted(samples_copy, 0.50);
        snapshot.latency.p95_us = percentile_of_sorted(samples_copy, 0.95);
        snapshot.latency.p99_us = percentile_of_sorted(samples_copy, 0.99);
    }

    std::uint64_t live_in = 0;
    std::uint64_t live_out = 0;
    {
        std::lock_guard lock(connections_mutex_);
        for (const auto& [ptr, conn] : connections_)
        {
            static_cast<void>(ptr);
            live_in += conn->total_bytes_received();
            live_out += conn->total_bytes_sent();
        }
    }
    snapshot.bytes_received = closed_bytes_received_.load(std::memory_order_relaxed) + live_in;
    snapshot.bytes_sent = closed_bytes_sent_.load(std::memory_order_relaxed) + live_out;
    snapshot.accepted_connections = accepted_connections_.load(std::memory_order_relaxed);
    snapshot.connections_rejected = connections_rejected_.load(std::memory_order_relaxed);
    snapshot.timeout_disconnects = timeout_disconnects_.load(std::memory_order_relaxed);

    snapshot.iocp.worker_count = worker_count();
    snapshot.iocp.accept_depth = config_.accept_depth;
    snapshot.iocp.completed_operations = io_context_.completed_operations();
    snapshot.iocp.pending_operations = io_context_.pending_operations();
    snapshot.iocp.pending_receives = io_context_.pending_receives();
    snapshot.iocp.pending_sends = io_context_.pending_sends();

    if (task_executor_)
    {
        snapshot.executor = task_executor_->snapshot();
    }
    return snapshot;
}

std::vector<ConnectionInfo> Server::connections_snapshot() const
{
    std::vector<std::shared_ptr<Connection>> live;
    {
        std::lock_guard lock(connections_mutex_);
        live.reserve(connections_.size());
        for (const auto& [connection, owner] : connections_)
        {
            static_cast<void>(connection);
            live.push_back(owner);
        }
    }
    std::vector<ConnectionInfo> result;
    result.reserve(live.size());
    for (const auto& connection : live)
    {
        auto stats = connection->stats();
        result.push_back(ConnectionInfo{
            std::move(stats.remote_endpoint),
            stats.age_ms,
            stats.requests_served,
            stats.bytes_received,
            stats.bytes_sent});
    }
    std::sort(result.begin(), result.end(), [](const ConnectionInfo& a, const ConnectionInfo& b)
    {
        return a.age_ms > b.age_ms;
    });
    return result;
}

std::uint64_t Server::uptime_ms() const noexcept
{
    const auto started = start_steady_ms_.load(std::memory_order_acquire);
    if (started == 0)
    {
        return 0;
    }
    const auto elapsed = steady_time_ms() - started;
    return elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0;
}

std::size_t Server::worker_count() const noexcept
{
    return live_worker_count_.load(std::memory_order_acquire);
}

std::size_t Server::accept_depth() const noexcept
{
    return config_.accept_depth;
}

std::int64_t Server::started_at_unix_ms() const noexcept
{
    return started_at_unix_ms_.load(std::memory_order_acquire);
}

const ServerConfig& Server::config() const noexcept
{
    return config_;
}

std::error_code Server::open_listener()
{
    const SOCKET listener = WSASocketW(
        AF_INET,
        SOCK_STREAM,
        IPPROTO_TCP,
        nullptr,
        0,
        WSA_FLAG_OVERLAPPED);
    if (listener == INVALID_SOCKET)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    {
        std::lock_guard lock(listener_mutex_);
        listener_socket_ = listener;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(config_.port);
    const int address_result = InetPtonA(AF_INET, config_.bind_address.c_str(), &address.sin_addr);
    if (address_result != 1)
    {
        return address_result == SOCKET_ERROR
            ? std::error_code(WSAGetLastError(), std::system_category())
            : std::make_error_code(std::errc::invalid_argument);
    }

    // SO_REUSEADDR (not EXCLUSIVEADDRUSE): allows immediate restart on the
    // same port while accepted sockets sit in TIME_WAIT; the exclusive-use
    // lockout made restarts fail with WSAEADDRINUSE for ~120s.
    BOOL reuse = TRUE;
    if (setsockopt(
            listener,
            SOL_SOCKET,
            SO_REUSEADDR,
            reinterpret_cast<const char*>(&reuse),
            sizeof(reuse)) == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    if (bind(
            listener,
            reinterpret_cast<const sockaddr*>(&address),
            sizeof(address)) == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    if (listen(listener, SOMAXCONN) == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }

    int address_length = sizeof(address);
    if (getsockname(
            listener,
            reinterpret_cast<sockaddr*>(&address),
            &address_length) == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    bound_port_.store(ntohs(address.sin_port), std::memory_order_release);
    return io_context_.associate_socket(listener);
}

std::error_code Server::post_accept()
{
    std::lock_guard lock(listener_mutex_);
    if (stopping_.load(std::memory_order_acquire)
        || listener_socket_ == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::operation_canceled);
    }

    auto operation = std::make_unique<IoOperation>(
        nullptr,
        IoOperationType::Accept,
        WSABUF{});
    operation->accept_addresses.resize(2 * (sizeof(sockaddr_storage) + 16));
    operation->completion_handler = [this](
                                        IoOperation& completed,
                                        std::error_code error,
                                        DWORD)
    {
        handle_accept(completed, error);
    };
    const SOCKET accepted_socket = WSASocketW(
        AF_INET,
        SOCK_STREAM,
        IPPROTO_TCP,
        nullptr,
        0,
        WSA_FLAG_OVERLAPPED);
    if (accepted_socket == INVALID_SOCKET)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    operation->accepted_socket = accepted_socket;
    return io_context_.submit(listener_socket_, std::move(operation));
}

void Server::handle_accept(IoOperation& operation, std::error_code error)
{
    if (error)
    {
        if (!stopping_.load(std::memory_order_acquire))
        {
            if (is_transient_accept_error(error.value()))
            {
                if (const auto repost_error = post_accept())
                {
                    std::cerr << "Could not replenish AcceptEx: " << repost_error.message() << '\n';
                    request_stop();
                }
            }
            else
            {
                std::cerr << "AcceptEx failed: " << error.message() << '\n';
                request_stop();
            }
        }
        return;
    }

    SocketGuard accepted_socket(std::exchange(operation.accepted_socket, INVALID_SOCKET));
    {
        // Small keep-alive responses must not wait on Nagle + delayed ACK.
        BOOL no_delay = TRUE;
        setsockopt(
            accepted_socket.get(),
            IPPROTO_TCP,
            TCP_NODELAY,
            reinterpret_cast<const char*>(&no_delay),
            sizeof(no_delay));
    }
    std::error_code update_error;
    {
        std::lock_guard lock(listener_mutex_);
        if (stopping_.load(std::memory_order_acquire)
            || listener_socket_ == INVALID_SOCKET)
        {
            return;
        }
        update_error = SocketOps::update_accept_context(accepted_socket.get(), listener_socket_);
    }
    if (update_error)
    {
        if (!stopping_.load(std::memory_order_acquire))
        {
            std::cerr << "Could not initialize accepted socket: " << update_error.message() << '\n';
            request_stop();
        }
        return;
    }
    if (stopping_.load(std::memory_order_acquire))
    {
        return;
    }

    std::shared_ptr<Connection> connection;
    std::string remote_endpoint;
    {
        // getpeername() on an AcceptEx-accepted socket returns an untouched
        // buffer on Windows. The kernel writes both sockaddrs into the
        // AcceptEx output: local at offset 0, remote at one address slot.
        constexpr std::size_t address_slot = sizeof(sockaddr_storage) + 16;
        if (operation.accept_addresses.size() >= address_slot * 2)
        {
            const auto* remote = reinterpret_cast<const sockaddr_storage*>(
                operation.accept_addresses.data() + address_slot);
            if (remote->ss_family == AF_INET)
            {
                const auto* address = reinterpret_cast<const sockaddr_in*>(remote);
                char buffer[INET_ADDRSTRLEN] = {};
                if (InetNtopA(AF_INET, &address->sin_addr, buffer, sizeof(buffer)) != nullptr)
                {
                    remote_endpoint = std::string(buffer) + ":"
                        + std::to_string(ntohs(address->sin_port));
                }
            }
        }
    }

    try
    {
        Connection::RequestHandler handler = request_handler_;
        Connection::CloseHandler close_handler = [this](Connection* closed_connection)
        {
            remove_connection(closed_connection);
        };
        ConnectionLimits conn_limits;
        conn_limits.max_pending_requests = config_.max_pending_requests_per_connection;
        conn_limits.max_queued_output_bytes = config_.max_queued_output_bytes;
        connection = Connection::create(
            io_context_,
            accepted_socket.release(),
            std::move(handler),
            config_.parser_limits,
            std::move(close_handler),
            [this](const HttpRequest& request, std::string_view response, std::uint64_t duration_us)
            {
                record_request(request, response, duration_us);
            },
            task_executor_.get(),
            conn_limits,
            streaming_handler_);
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Could not create HTTP connection: " << exception.what() << '\n';
        const auto failures = consecutive_accept_failures_.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (failures > 100)
        {
            std::cerr << "Too many consecutive accept failures; stopping server.\n";
            request_stop();
        }
        else
        {
            Sleep(10); // avoid a tight accept/log loop under resource pressure
        }
    }

    if (connection)
    {
        consecutive_accept_failures_.store(0, std::memory_order_release);
        bool registered = false;
        bool over_limit = false;
        {
            std::lock_guard lock(connections_mutex_);
            if (!stopping_.load(std::memory_order_acquire))
            {
                if (connections_.size() >= config_.max_connections)
                {
                    over_limit = true;
                }
                else
                {
                    connections_.emplace(connection.get(), connection);
                    registered = true;
                }
            }
        }
        if (registered)
        {
            accepted_connections_.fetch_add(1, std::memory_order_relaxed);
            connection->set_remote_endpoint(remote_endpoint);
            if (const auto start_error = connection->start())
            {
                std::cerr << "Could not start HTTP connection: " << start_error.message() << '\n';
            }
        }
        else
        {
            if (over_limit)
            {
                connections_rejected_.fetch_add(1, std::memory_order_relaxed);
            }
            connection->close();
        }
    }

    if (!stopping_.load(std::memory_order_acquire))
    {
        if (const auto repost_error = post_accept())
        {
            std::cerr << "Could not replenish AcceptEx: " << repost_error.message() << '\n';
            request_stop();
        }
    }
}

void Server::remove_connection(Connection* connection) noexcept
{
    std::lock_guard lock(connections_mutex_);
    const auto it = connections_.find(connection);
    if (it != connections_.end())
    {
        closed_bytes_received_.fetch_add(it->second->total_bytes_received(), std::memory_order_relaxed);
        closed_bytes_sent_.fetch_add(it->second->total_bytes_sent(), std::memory_order_relaxed);
        connections_.erase(it);
    }
}

void Server::record_request(
    const HttpRequest& request,
    std::string_view response,
    std::uint64_t duration_us) noexcept
{
    constexpr std::size_t max_tracked_routes = 64;
    constexpr std::string_view other_route = "<other>";

    std::lock_guard lock(metrics_mutex_);
    ++metrics_.requests;
    metrics_.request_body_bytes += request.body.size();
    metrics_.response_bytes_generated += response.size();

    latency_samples_[latency_sample_cursor_] = duration_us;
    latency_sample_cursor_ = (latency_sample_cursor_ + 1) % latency_ring_capacity;
    if (latency_sample_count_ < latency_ring_capacity)
    {
        ++latency_sample_count_;
    }

    const auto status = response_status_code(response);
    if (status >= 400)
    {
        ++metrics_.error_responses;
    }
    if (status != 0)
    {
        try
        {
            ++metrics_.responses_by_status[status];
        }
        catch (const std::bad_alloc&)
        {
            // Status tracking is best-effort; the request itself already succeeded.
            ++metrics_.route_tracking_dropped;
        }
    }

    constexpr std::size_t max_recent_events = 120;
    try
    {
        RequestEvent event;
        event.sequence = next_event_sequence_++;
        event.timestamp_ms = unix_time_ms();
        event.method = std::string(method_name(request.method));
        event.target = request.target.size() > 256
            ? std::string("<long-target>")
            : request.target;
        event.status = status;
        event.request_body_bytes = request.body.size();
        event.response_bytes = response.size();
        event.duration_us = duration_us;
        metrics_.recent_events.push_back(std::move(event));
        while (metrics_.recent_events.size() > max_recent_events)
        {
            metrics_.recent_events.pop_front();
        }
    }
    catch (const std::bad_alloc&)
    {
        // The event ring is a bounded diagnostic; drop it under memory pressure.
        ++metrics_.route_tracking_dropped;
    }

    auto route = std::string_view(request.target);
    if (const auto query_start = route.find('?'); query_start != std::string_view::npos)
    {
        route = route.substr(0, query_start);
    }
    if (route.empty())
    {
        route = "/";
    }
    if (route.size() > 256)
    {
        route = "<long-target>";
    }

    const auto existing = metrics_.requests_by_route.find(route);
    if (existing != metrics_.requests_by_route.end())
    {
        ++existing->second;
        return;
    }

    try
    {
        if (metrics_.requests_by_route.size() < max_tracked_routes - 1)
        {
            metrics_.requests_by_route.emplace(std::string(route), 1);
        }
        else
        {
            auto [other, inserted] = metrics_.requests_by_route.try_emplace(
                std::string(other_route),
                0);
            static_cast<void>(inserted);
            ++other->second;
            ++metrics_.route_tracking_dropped; // folded into <other>: count the loss
        }
    }
    catch (const std::bad_alloc&)
    {
        ++metrics_.route_tracking_dropped;
    }
}

void Server::worker_loop() noexcept
{
    try
    {
        io_context_.run();
    }
    catch (const std::exception& exception)
    {
        std::cerr << "IOCP worker stopped after an error: " << exception.what() << '\n';
        request_stop();
    }
    catch (...)
    {
        std::cerr << "IOCP worker stopped after an unknown error.\n";
        request_stop();
    }
}

void Server::timeout_loop() noexcept
{
    const DWORD interval = static_cast<DWORD>(
        std::clamp<std::uint64_t>(config_.timeout_sweep_interval_ms, 25, 5000));
    while (!stopping_.load(std::memory_order_acquire))
    {
        const DWORD wait_result = WaitForSingleObject(shutdown_event_, interval);
        if (wait_result == WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire))
        {
            break;
        }

        const auto now_ms = steady_time_ms();
        std::vector<std::shared_ptr<Connection>> expired;
        {
            std::lock_guard lock(connections_mutex_);
            for (const auto& [ptr, conn] : connections_)
            {
                static_cast<void>(ptr);
                if (conn->is_expired(
                        now_ms,
                        config_.idle_timeout_ms,
                        config_.header_timeout_ms,
                        config_.body_timeout_ms))
                {
                    expired.push_back(conn);
                }
            }
        }
        for (const auto& conn : expired)
        {
            timeout_disconnects_.fetch_add(1, std::memory_order_relaxed);
            conn->close(std::make_error_code(std::errc::timed_out));
        }
    }
}

void Server::close_listener() noexcept
{
    std::lock_guard lock(listener_mutex_);
    const SOCKET listener = std::exchange(listener_socket_, INVALID_SOCKET);
    if (listener != INVALID_SOCKET)
    {
        closesocket(listener);
    }
}

}
