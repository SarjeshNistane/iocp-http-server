#pragma once

#include "http_server/http_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>

namespace http_server
{

struct StreamingLimits
{
    std::size_t max_chunk_bytes{64 * 1024};
    std::size_t max_buffered_bytes{256 * 1024};
};

// Incremental HTTP/1.1 chunked response writer. Must be driven from an
// application worker thread (never an IOCP completion worker). Applies bounded
// backpressure against Connection's queued output bytes and respects both
// client disconnect and cooperative std::stop_token cancellation.
class ChunkedResponseWriter
{
public:
    using SendFn = std::function<std::error_code(std::string_view, bool /*close_after*/)>;
    using WaitFn = std::function<std::error_code(std::size_t /*needed_bytes*/, std::stop_token)>;
    using CloseFn = std::function<void(std::error_code)>;
    using IsClosedFn = std::function<bool()>;

    ChunkedResponseWriter(
        HttpMethod method,
        bool keep_alive,
        std::stop_token stop_token,
        StreamingLimits limits,
        SendFn send_fn,
        WaitFn wait_fn,
        CloseFn close_fn,
        IsClosedFn is_closed_fn);

    ChunkedResponseWriter(const ChunkedResponseWriter&) = delete;
    ChunkedResponseWriter& operator=(const ChunkedResponseWriter&) = delete;

    // Sends status line + headers with Transfer-Encoding: chunked (never Content-Length).
    std::error_code write_head(
        unsigned int status = 200,
        std::string_view reason = "OK",
        std::string_view content_type = "application/octet-stream");

    // Formats and queues a single HTTP/1.1 chunk. Blocks with backpressure on
    // the app worker thread until buffer capacity is available or cancelled.
    std::error_code write_chunk(std::string_view data);

    // Emits the terminating zero-length chunk (0\r\n\r\n). Safe to call once.
    std::error_code finish();

    // If headers have not yet been sent, emits a 500 error response. Otherwise
    // closes the connection to avoid sending a malformed second response.
    void fail(std::error_code reason = {}) noexcept;

    bool head_sent() const noexcept { return head_sent_; }
    bool finished() const noexcept { return finished_; }
    bool failed() const noexcept { return failed_; }
    std::uint64_t bytes_written() const noexcept { return bytes_written_; }
    std::uint64_t chunks_written() const noexcept { return chunks_written_; }

private:
    bool bodyless_response() const noexcept;
    static std::string format_chunk(std::string_view data);

    HttpMethod method_;
    bool keep_alive_;
    std::stop_token stop_token_;
    StreamingLimits limits_;
    SendFn send_fn_;
    WaitFn wait_fn_;
    CloseFn close_fn_;
    IsClosedFn is_closed_fn_;

    unsigned int status_{200};
    bool head_sent_{false};
    bool finished_{false};
    bool failed_{false};
    std::uint64_t bytes_written_{0};
    std::uint64_t chunks_written_{0};
};

// Formats a complete framed HTTP/1.1 chunk for reuse in tests and framing checks.
std::string format_http_chunk(std::string_view data);

}
