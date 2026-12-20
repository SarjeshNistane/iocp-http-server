#pragma once

#include "http_server/connection.hpp"
#include "http_server/socket_ops.hpp"
#include "http_server/task_executor.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace http_server
{

struct ServerConfig
{
    std::string bind_address{"127.0.0.1"};
    std::uint16_t port{8080};
    std::size_t worker_count{0};
    std::size_t accept_depth{0};
    std::size_t app_worker_count{0};
    std::size_t app_queue_capacity{1024};
    std::size_t max_pending_requests_per_connection{64};
    std::size_t max_connections{4096};
    std::uint64_t idle_timeout_ms{30000};
    std::uint64_t header_timeout_ms{10000};
    std::uint64_t body_timeout_ms{30000};
    std::uint64_t timeout_sweep_interval_ms{250};
    std::uint64_t shutdown_grace_ms{5000};
    std::size_t max_queued_output_bytes{2 * 1024 * 1024};
    HttpParserLimits parser_limits{};
};

struct RequestEvent
{
    std::uint64_t sequence{0};
    std::int64_t timestamp_ms{0}; // Unix epoch milliseconds, recorded when the response was generated.
    std::string method;
    std::string target;
    std::uint32_t status{0};
    std::uint64_t request_body_bytes{0};
    std::uint64_t response_bytes{0};
    std::uint64_t duration_us{0}; // handler execution time, server-measured
};

struct ConnectionInfo
{
    std::string remote_endpoint;
    std::uint64_t age_ms{0};
    std::uint64_t requests_served{0};
    std::uint64_t bytes_received{0};
    std::uint64_t bytes_sent{0};
};

struct LatencySnapshot
{
    std::uint64_t avg_us{0};
    std::uint64_t p50_us{0};
    std::uint64_t p95_us{0};
    std::uint64_t p99_us{0};
    std::size_t sample_count{0};
};

struct IocpMetricsSnapshot
{
    std::size_t worker_count{0};
    std::size_t accept_depth{0};
    std::uint64_t completed_operations{0};
    std::size_t pending_operations{0};
    std::size_t pending_receives{0};
    std::size_t pending_sends{0};
};

struct ServerMetricsSnapshot
{
    std::uint64_t requests{0};
    std::uint64_t error_responses{0};
    std::uint64_t request_body_bytes{0};
    std::uint64_t response_bytes_generated{0};
    std::uint64_t bytes_received{0};
    std::uint64_t bytes_sent{0};
    std::uint64_t accepted_connections{0};
    std::uint64_t connections_rejected{0};
    std::uint64_t timeout_disconnects{0};
    std::uint64_t route_tracking_dropped{0};
    LatencySnapshot latency;
    IocpMetricsSnapshot iocp;
    ExecutorSnapshot executor;
    std::map<std::string, std::uint64_t, std::less<>> requests_by_route;
    std::map<std::uint32_t, std::uint64_t> responses_by_status;
    std::deque<RequestEvent> recent_events; // Oldest first; bounded ring of the latest requests.
};

class Server
{
public:
    Server(ServerConfig config, Connection::RequestHandler request_handler);
    ~Server();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    std::error_code start();
    std::error_code run();
    std::error_code stop();
    void request_stop() noexcept;
    void set_streaming_handler(Connection::StreamingHandler handler);

    std::uint16_t port() const noexcept;
    std::size_t active_connection_count() const noexcept;
    ServerMetricsSnapshot metrics_snapshot() const;
    std::vector<ConnectionInfo> connections_snapshot() const;
    std::uint64_t uptime_ms() const noexcept;
    std::size_t worker_count() const noexcept;
    std::size_t accept_depth() const noexcept;
    std::int64_t started_at_unix_ms() const noexcept;
    const ServerConfig& config() const noexcept;

private:
    std::error_code open_listener();
    std::error_code post_accept();
    void handle_accept(IoOperation& operation, std::error_code error);
    void remove_connection(Connection* connection) noexcept;
    void record_request(const HttpRequest& request, std::string_view response, std::uint64_t duration_us) noexcept;
    void worker_loop() noexcept;
    void timeout_loop() noexcept;
    void close_listener() noexcept;

    static constexpr std::size_t latency_ring_capacity = 512;

    WinsockRuntime winsock_;
    IoContext io_context_;
    ServerConfig config_;
    Connection::RequestHandler request_handler_;
    Connection::StreamingHandler streaming_handler_;
    std::unique_ptr<TaskExecutor> task_executor_;
    HANDLE shutdown_event_{nullptr};
    SOCKET listener_socket_{INVALID_SOCKET};
    mutable std::mutex listener_mutex_;
    mutable std::mutex connections_mutex_;
    mutable std::mutex metrics_mutex_;
    mutable std::mutex lifecycle_mutex_;
    std::unordered_map<Connection*, std::shared_ptr<Connection>> connections_;
    ServerMetricsSnapshot metrics_;
    std::array<std::uint64_t, latency_ring_capacity> latency_samples_{};
    std::size_t latency_sample_count_{0};
    std::size_t latency_sample_cursor_{0};
    std::vector<std::thread> workers_;
    std::thread timeout_thread_;
    std::atomic_bool stopping_{false};
    bool started_{false};
    bool stopped_{false};
    std::atomic_uint16_t bound_port_{0};
    // Lock-free telemetry state: uptime_ms()/worker_count() are called from
    // request handlers while stop() holds lifecycle_mutex_ across joins —
    // taking that mutex there deadlocks shutdown (audit P0).
    std::atomic<std::int64_t> start_steady_ms_{0};
    std::atomic<std::int64_t> started_at_unix_ms_{0};
    std::atomic<std::size_t> live_worker_count_{0};
    std::atomic<std::size_t> consecutive_accept_failures_{0};
    std::atomic<std::uint64_t> closed_bytes_received_{0};
    std::atomic<std::uint64_t> closed_bytes_sent_{0};
    std::atomic<std::uint64_t> accepted_connections_{0};
    std::atomic<std::uint64_t> connections_rejected_{0};
    std::atomic<std::uint64_t> timeout_disconnects_{0};
    std::uint64_t next_event_sequence_{1};
};

}
