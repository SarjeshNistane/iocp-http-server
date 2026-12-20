#include "http_server/streaming.hpp"

#include <charconv>
#include <utility>

namespace http_server
{

std::string format_http_chunk(std::string_view data)
{
    char hex_buf[32]{};
    const auto res = std::to_chars(hex_buf, hex_buf + sizeof(hex_buf), data.size(), 16);
    std::string out;
    const auto hex_len = static_cast<std::size_t>(res.ptr - hex_buf);
    out.reserve(hex_len + 2 + data.size() + 2);
    out.append(hex_buf, hex_len);
    out.append("\r\n", 2);
    out.append(data);
    out.append("\r\n", 2);
    return out;
}

ChunkedResponseWriter::ChunkedResponseWriter(
    HttpMethod method,
    bool keep_alive,
    std::stop_token stop_token,
    StreamingLimits limits,
    SendFn send_fn,
    WaitFn wait_fn,
    CloseFn close_fn,
    IsClosedFn is_closed_fn)
    : method_(method),
      keep_alive_(keep_alive),
      stop_token_(std::move(stop_token)),
      limits_(limits),
      send_fn_(std::move(send_fn)),
      wait_fn_(std::move(wait_fn)),
      close_fn_(std::move(close_fn)),
      is_closed_fn_(std::move(is_closed_fn))
{
}

bool ChunkedResponseWriter::bodyless_response() const noexcept
{
    return method_ == HttpMethod::Head
        || status_ == 204
        || status_ == 304
        || (status_ >= 100 && status_ < 200);
}

std::string ChunkedResponseWriter::format_chunk(std::string_view data)
{
    return format_http_chunk(data);
}

std::error_code ChunkedResponseWriter::write_head(
    unsigned int status,
    std::string_view reason,
    std::string_view content_type)
{
    if (head_sent_ || finished_ || failed_)
    {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    if (stop_token_.stop_requested() || (is_closed_fn_ && is_closed_fn_()))
    {
        failed_ = true;
        return std::make_error_code(std::errc::operation_canceled);
    }

    status_ = status;
    std::string header = "HTTP/1.1 " + std::to_string(status) + " " + std::string(reason)
        + "\r\nContent-Type: " + std::string(content_type)
        + "\r\nConnection: " + (keep_alive_ ? "keep-alive" : "close");
    if (!bodyless_response())
    {
        header += "\r\nTransfer-Encoding: chunked";
    }
    else if (status != 204 && status != 304 && !(status >= 100 && status < 200))
    {
        header += "\r\nContent-Length: 0";
    }
    header += "\r\n\r\n";

    if (wait_fn_)
    {
        if (const auto err = wait_fn_(header.size(), stop_token_))
        {
            failed_ = true;
            return err;
        }
    }
    const auto err = send_fn_(header, false);
    if (err)
    {
        failed_ = true;
        return err;
    }
    head_sent_ = true;
    bytes_written_ += header.size();
    return {};
}

std::error_code ChunkedResponseWriter::write_chunk(std::string_view data)
{
    if (!head_sent_ || finished_ || failed_)
    {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    if (data.empty() || bodyless_response())
    {
        return {};
    }
    if (data.size() > limits_.max_chunk_bytes)
    {
        return std::make_error_code(std::errc::message_size);
    }
    if (stop_token_.stop_requested() || (is_closed_fn_ && is_closed_fn_()))
    {
        failed_ = true;
        return std::make_error_code(std::errc::operation_canceled);
    }

    const auto framed = format_chunk(data);
    if (wait_fn_)
    {
        if (const auto err = wait_fn_(framed.size(), stop_token_))
        {
            failed_ = true;
            return err;
        }
    }
    const auto err = send_fn_(framed, false);
    if (err)
    {
        failed_ = true;
        return err;
    }
    bytes_written_ += framed.size();
    ++chunks_written_;
    return {};
}

std::error_code ChunkedResponseWriter::finish()
{
    if (!head_sent_ || finished_ || failed_)
    {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    if (bodyless_response())
    {
        finished_ = true;
        if (!keep_alive_)
        {
            if (close_fn_)
            {
                close_fn_({});
            }
        }
        return {};
    }
    if (stop_token_.stop_requested() || (is_closed_fn_ && is_closed_fn_()))
    {
        failed_ = true;
        return std::make_error_code(std::errc::operation_canceled);
    }

    constexpr std::string_view terminator = "0\r\n\r\n";
    if (wait_fn_)
    {
        if (const auto err = wait_fn_(terminator.size(), stop_token_))
        {
            failed_ = true;
            return err;
        }
    }
    const auto err = send_fn_(terminator, !keep_alive_);
    if (err)
    {
        failed_ = true;
        return err;
    }
    bytes_written_ += terminator.size();
    finished_ = true;
    return {};
}

void ChunkedResponseWriter::fail(std::error_code reason) noexcept
{
    if (failed_ || finished_)
    {
        return;
    }
    failed_ = true;
    if (!head_sent_ && send_fn_)
    {
        constexpr std::string_view err_resp =
            "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        static_cast<void>(send_fn_(err_resp, true));
        return;
    }
    if (close_fn_)
    {
        close_fn_(reason ? reason : std::make_error_code(std::errc::connection_aborted));
    }
}

}
