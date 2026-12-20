#pragma once

#include "http_server/buffer.hpp"
#include "http_server/http_parser.hpp"
#include "http_server/io_context.hpp"
#include "http_server/streaming.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>

namespace http_server
{

class TaskExecutor;

enum class ConnectionPhase : std::uint8_t
{
    Idle,
    ReadingHeaders,
    ReadingBody,
    Writing
};

struct ConnectionLimits
{
    std::size_t max_pending_requests{64};
    std::size_t max_queued_output_bytes{2 * 1024 * 1024};
};

class Connection : public std::enable_shared_from_this<Connection>
{
public:
    // The handler returns a complete serialized HTTP response.
    using RequestHandler = std::function<std::string(const HttpRequest&)>;
    using CloseHandler = std::function<void(Connection*)>;
    // Optional streaming handler: return true if the request was handled by writing
    // incremental chunks via ChunkedResponseWriter, or false to fall through to
    // the standard RequestHandler.
    using StreamingHandler = std::function<bool(const HttpRequest&, ChunkedResponseWriter&)>;
    using RequestObserver = std::function<void(const HttpRequest&, std::string_view, std::uint64_t duration_us)>;

    // The IOCP context, optional TaskExecutor, and Winsock runtime must outlive this connection.
    static std::shared_ptr<Connection> create(
        IoContext& io_context,
        SOCKET socket,
        RequestHandler request_handler,
        HttpParserLimits parser_limits = {},
        CloseHandler close_handler = {},
        RequestObserver request_observer = {},
        TaskExecutor* task_executor = nullptr,
        ConnectionLimits connection_limits = {},
        StreamingHandler streaming_handler = {});

    ~Connection();

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    std::error_code start();
    void close(std::error_code reason = {}) noexcept;
    bool is_closed() const noexcept;
    std::error_code terminal_error() const;

    // Live per-socket telemetry for the dashboard's connection inspector.
    struct Stats
    {
        std::string remote_endpoint;
        std::uint64_t age_ms{0};
        std::uint64_t requests_served{0};
        std::uint64_t bytes_received{0};
        std::uint64_t bytes_sent{0};
    };

    void set_remote_endpoint(std::string endpoint);
    Stats stats() const;
    std::uint64_t total_bytes_received() const noexcept;
    std::uint64_t total_bytes_sent() const noexcept;
    bool is_expired(
        std::int64_t now_steady_ms,
        std::uint64_t idle_timeout_ms,
        std::uint64_t header_timeout_ms,
        std::uint64_t body_timeout_ms) const noexcept;

private:
    friend class IoContext;

    struct OrderedResponse
    {
        std::string payload;
        bool close_after_send{false};
    };

    Connection(
        IoContext& io_context,
        SOCKET socket,
        RequestHandler request_handler,
        HttpParserLimits parser_limits,
        CloseHandler close_handler,
        RequestObserver request_observer,
        TaskExecutor* task_executor,
        ConnectionLimits connection_limits,
        StreamingHandler streaming_handler);

    void on_completion(const IoOperation& operation, std::error_code error, DWORD bytes_transferred);
    std::error_code start_receive();
    std::error_code start_send_locked();
    std::error_code queue_response(std::string_view response, bool close_after_send = false);
    std::error_code wait_for_output_capacity(std::size_t needed_bytes, std::stop_token token);
    std::error_code wait_for_response_turn(std::uint64_t sequence, std::stop_token token);
    void advance_after_stream(std::uint64_t sequence, bool close_after_stream);
    std::error_code process_received_data();
    std::error_code execute_request_inline(const HttpRequest& request, std::uint64_t sequence);
    std::error_code submit_request_task(HttpRequest request, std::uint64_t sequence);
    std::error_code complete_ordered_response(
        std::uint64_t sequence,
        std::string response,
        bool close_after_send);
    void mark_close_after_send() noexcept;
    std::error_code fill_send_buffer_locked();
    void update_activity() noexcept;
    void update_phase_from_parser() noexcept;

    static std::string make_error_response(HttpStatusCode status);

    static constexpr std::size_t receive_buffer_limit = 64 * 1024;
    static constexpr std::size_t send_buffer_limit = 64 * 1024;

    IoContext& io_context_;
    SOCKET socket_;
    RequestHandler request_handler_;
    CloseHandler close_handler_;
    RequestObserver request_observer_;
    TaskExecutor* task_executor_{nullptr};
    ConnectionLimits connection_limits_{};
    StreamingHandler streaming_handler_{};
    HttpParser parser_;
    ByteBuffer receive_buffer_;
    ByteBuffer send_buffer_;

    std::atomic_bool started_{false};
    std::atomic_bool closed_{false};
    std::atomic_bool receive_pending_{false};
    std::atomic<std::uint64_t> bytes_received_{0};
    std::atomic<std::uint64_t> bytes_sent_{0};
    std::atomic<std::uint64_t> requests_served_{0};
    std::atomic<std::size_t> in_flight_requests_{0};
    std::atomic<std::int64_t> created_steady_ms_{0};
    std::atomic<std::int64_t> last_activity_steady_ms_{0};
    std::atomic<std::int64_t> request_started_steady_ms_{0};
    std::atomic<ConnectionPhase> phase_{ConnectionPhase::Idle};
    mutable std::mutex endpoint_mutex_;
    std::string remote_endpoint_;

    // Serializes completion handling per connection (strand). Without it a
    // send completion can post a receive while another worker is still
    // processing pipelined requests — parser_/receive_buffer_ race (P0).
    std::mutex completion_mutex_;
    mutable std::mutex socket_mutex_;
    std::error_code terminal_error_;

    // Preserves strict HTTP/1.1 FIFO response ordering across concurrent app workers.
    std::mutex response_order_mutex_;
    std::condition_variable response_order_cv_;
    std::uint64_t next_request_seq_{0};
    std::uint64_t next_response_seq_{0};
    bool close_scheduled_{false};
    std::map<std::uint64_t, OrderedResponse> pending_responses_;

    std::mutex output_mutex_;
    std::condition_variable output_cv_;
    std::deque<std::string> pending_output_;
    std::size_t pending_output_offset_{0};
    std::size_t queued_output_bytes_{0};
    bool send_pending_{false};
    bool close_after_send_{false};
};

}
