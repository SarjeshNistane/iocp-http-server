#pragma once

#include "http_server/buffer.hpp"
#include "http_server/http_parser.hpp"
#include "http_server/io_context.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

namespace http_server
{

class Connection : public std::enable_shared_from_this<Connection>
{
public:
    // The handler returns a complete serialized HTTP response.
    using RequestHandler = std::function<std::string(const HttpRequest&)>;
    using CloseHandler = std::function<void(Connection*)>;
    using RequestObserver = std::function<void(const HttpRequest&, std::string_view)>;

    // The IOCP context and Winsock runtime must outlive this connection.
    static std::shared_ptr<Connection> create(
        IoContext& io_context,
        SOCKET socket,
        RequestHandler request_handler,
        HttpParserLimits parser_limits = {},
        CloseHandler close_handler = {},
        RequestObserver request_observer = {});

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

private:
    friend class IoContext;

    Connection(
        IoContext& io_context,
        SOCKET socket,
        RequestHandler request_handler,
        HttpParserLimits parser_limits,
        CloseHandler close_handler,
        RequestObserver request_observer);

    void on_completion(const IoOperation& operation, std::error_code error, DWORD bytes_transferred);
    std::error_code start_receive();
    std::error_code start_send_locked();
    std::error_code queue_response(std::string_view response, bool close_after_send = false);
    std::error_code process_received_data();
    void mark_close_after_send() noexcept;
    std::error_code fill_send_buffer_locked();

    static std::string make_error_response(HttpStatusCode status);

    static constexpr std::size_t receive_buffer_limit = 64 * 1024;
    static constexpr std::size_t send_buffer_limit = 64 * 1024;
    static constexpr std::size_t max_queued_output_bytes = 2 * 1024 * 1024;

    IoContext& io_context_;
    SOCKET socket_;
    RequestHandler request_handler_;
    CloseHandler close_handler_;
    RequestObserver request_observer_;
    HttpParser parser_;
    ByteBuffer receive_buffer_;
    ByteBuffer send_buffer_;

    std::atomic_bool started_{false};
    std::atomic_bool closed_{false};
    std::atomic_bool receive_pending_{false};
    std::atomic<std::uint64_t> bytes_received_{0};
    std::atomic<std::uint64_t> bytes_sent_{0};
    std::atomic<std::uint64_t> requests_served_{0};
    std::atomic<std::int64_t> created_steady_ms_{0};
    mutable std::mutex endpoint_mutex_;
    std::string remote_endpoint_;

    // Serializes completion handling per connection (strand). Without it a
    // send completion can post a receive while another worker is still
    // processing pipelined requests — parser_/receive_buffer_ race (P0).
    std::mutex completion_mutex_;
    mutable std::mutex socket_mutex_;
    std::error_code terminal_error_;

    std::mutex output_mutex_;
    std::deque<std::string> pending_output_;
    std::size_t pending_output_offset_{0};
    std::size_t queued_output_bytes_{0};
    bool send_pending_{false};
    bool close_after_send_{false};
};

}
