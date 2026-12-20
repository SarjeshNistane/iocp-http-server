#include "http_server/router.hpp"
#include "http_server/server.hpp"
#include "http_server/streaming.hpp"
#include "http_server/task_executor.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <ws2tcpip.h>

namespace
{

void require(bool condition, std::string_view message)
{
    if (!condition)
    {
        throw std::runtime_error(std::string(message));
    }
}

class SocketGuard
{
public:
    explicit SocketGuard(SOCKET socket) : socket_(socket) {}
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    SocketGuard(SocketGuard&& other) noexcept
        : socket_(std::exchange(other.socket_, INVALID_SOCKET)) {}
    ~SocketGuard()
    {
        if (socket_ != INVALID_SOCKET)
        {
            closesocket(socket_);
        }
    }
    SOCKET get() const noexcept { return socket_; }

private:
    SOCKET socket_;
};

SocketGuard connect_local(std::uint16_t port, DWORD timeout_ms = 5000)
{
    const SOCKET sock = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, 0);
    if (sock == INVALID_SOCKET)
    {
        throw std::system_error(WSAGetLastError(), std::system_category(), "WSASocketW");
    }
    SocketGuard guard(sock);
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    InetPtonA(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
    {
        throw std::system_error(WSAGetLastError(), std::system_category(), "connect");
    }
    return guard;
}

void send_all(SOCKET sock, std::string_view data)
{
    std::size_t sent = 0;
    while (sent < data.size())
    {
        const int n = send(sock, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        if (n == SOCKET_ERROR)
        {
            throw std::system_error(WSAGetLastError(), std::system_category(), "send");
        }
        sent += static_cast<std::size_t>(n);
    }
}

std::string read_to_close(SOCKET sock)
{
    std::string out;
    char buf[4096];
    for (;;)
    {
        const int n = recv(sock, buf, sizeof(buf), 0);
        if (n == 0)
        {
            return out;
        }
        if (n == SOCKET_ERROR)
        {
            const int err = WSAGetLastError();
            if (err == WSAECONNRESET || err == WSAECONNABORTED)
            {
                return out;
            }
            throw std::system_error(err, std::system_category(), "recv");
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
}

std::string decode_chunked_body(std::string_view raw_body)
{
    std::string decoded;
    std::size_t pos = 0;
    while (pos < raw_body.size())
    {
        const auto crlf = raw_body.find("\r\n", pos);
        require(crlf != std::string_view::npos, "chunk size line missing CRLF");
        const std::string size_str(raw_body.substr(pos, crlf - pos));
        const auto chunk_len = static_cast<std::size_t>(std::stoul(size_str, nullptr, 16));
        pos = crlf + 2;
        if (chunk_len == 0)
        {
            require(raw_body.substr(pos, 2) == "\r\n", "missing final CRLF after zero chunk");
            return decoded;
        }
        require(pos + chunk_len + 2 <= raw_body.size(), "truncated chunk payload");
        decoded.append(raw_body.substr(pos, chunk_len));
        pos += chunk_len;
        require(raw_body.substr(pos, 2) == "\r\n", "chunk payload missing trailing CRLF");
        pos += 2;
    }
    throw std::runtime_error("chunked body missing terminating 0 chunk");
}

void test_chunk_helper_and_framing()
{
    require(http_server::format_http_chunk("hello") == "5\r\nhello\r\n", "chunk format mismatch");
    require(http_server::format_http_chunk("0123456789abcdef") == "10\r\n0123456789abcdef\r\n",
        "hex chunk length mismatch");
}

void test_cooperative_cancellation_and_grace_period()
{
    // Cooperative task observes stop_token promptly during stop().
    {
        http_server::TaskExecutor executor(2, 8);
        std::atomic_bool entered{false};
        std::atomic_bool saw_stop{false};

        require(
            executor.try_submit_cancellable([&](std::stop_token token)
            {
                entered.store(true, std::memory_order_release);
                while (!token.stop_requested())
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                saw_stop.store(true, std::memory_order_release);
            }),
            "cancellable task should be submitted");

        for (int i = 0; i < 200 && !entered.load(std::memory_order_acquire); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(entered.load(), "task should have started");
        executor.stop(false, std::chrono::milliseconds(500));
        require(saw_stop.load(), "task must observe std::stop_token cancellation");
        require(executor.state() == http_server::ExecutorState::Stopped, "executor should be Stopped");
        require(!executor.snapshot().shutdown_timed_out, "cooperative task should finish inside grace period");
    }

    // Non-cooperative task exceeding grace period sets shutdown_timed_out and still joins safely.
    {
        http_server::TaskExecutor executor(1, 4);
        std::atomic_bool entered{false};
        require(
            executor.try_submit_cancellable([&](std::stop_token)
            {
                entered.store(true, std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
            }),
            "non-cooperative task should be submitted");
        for (int i = 0; i < 200 && !entered.load(std::memory_order_acquire); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        executor.stop(false, std::chrono::milliseconds(20));
        require(executor.snapshot().shutdown_timed_out, "grace timeout should be recorded");
        require(executor.state() == http_server::ExecutorState::Stopped, "worker must still be joined cleanly");
    }
}

void test_streaming_end_to_end()
{
    http_server::ServerConfig config;
    config.port = 0;
    config.worker_count = 2;
    config.accept_depth = 4;
    config.app_worker_count = 4;
    config.app_queue_capacity = 32;
    // Deliberately tiny output buffer (32 KiB) so the 256 KiB stream MUST exercise
    // incremental transmission + backpressure rather than buffering everything.
    config.max_queued_output_bytes = 32 * 1024;

    http_server::Server server(config, [](const http_server::HttpRequest& req) -> std::string
    {
        if (req.target == "/after")
        {
            return "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nAFTER";
        }
        return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    });

    server.set_streaming_handler([](const http_server::HttpRequest& req, http_server::ChunkedResponseWriter& writer)
    {
        if (req.target == "/stream/small")
        {
            if (writer.write_head(200, "OK", "text/plain")) return true;
            if (writer.write_chunk("hello ")) return true;
            if (writer.write_chunk("chunked ")) return true;
            if (writer.write_chunk("world")) return true;
            static_cast<void>(writer.finish());
            return true;
        }
        if (req.target == "/stream/large")
        {
            if (writer.write_head(200, "OK", "application/octet-stream")) return true;
            const std::string block(8 * 1024, 'Z');
            for (int i = 0; i < 32; ++i) // 256 KiB total > 32 KiB buffer limit
            {
                if (writer.write_chunk(block)) return true;
            }
            static_cast<void>(writer.finish());
            return true;
        }
        if (req.target == "/stream/fail")
        {
            if (writer.write_head(200, "OK", "text/plain")) return true;
            static_cast<void>(writer.write_chunk("partial"));
            writer.fail();
            return true;
        }
        return false;
    });

    require(!server.start(), "streaming test server should start");
    const auto port = server.port();

    // 1. Small multi-chunk stream + pipelined follow-up request preserving FIFO order.
    {
        auto client = connect_local(port);
        send_all(
            client.get(),
            "GET /stream/small HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"
            "GET /after HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto raw = read_to_close(client.get());
        const auto sep = raw.find("\r\n\r\n");
        require(sep != std::string::npos, "missing header separator in stream response");
        const auto head1 = raw.substr(0, sep);
        require(head1.find("Transfer-Encoding: chunked") != std::string::npos, "must use chunked framing");
        require(head1.find("Content-Length:") == std::string::npos, "must NOT send Content-Length with chunked");
        const auto term = raw.find("0\r\n\r\n", sep + 4);
        require(term != std::string::npos, "missing chunk terminator");
        const auto decoded = decode_chunked_body(raw.substr(sep + 4, term + 5 - (sep + 4)));
        require(decoded == "hello chunked world", "decoded stream body mismatch");
        const auto second = raw.substr(term + 5);
        require(second.find("200 OK") != std::string::npos && second.find("AFTER") != std::string::npos,
            "pipelined request after stream must follow cleanly in order");
    }

    // 2. Large stream (256 KiB) through 32 KiB bounded send queue.
    {
        auto client = connect_local(port);
        send_all(client.get(), "GET /stream/large HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto raw = read_to_close(client.get());
        const auto sep = raw.find("\r\n\r\n");
        require(sep != std::string::npos, "missing headers in large stream");
        const auto decoded = decode_chunked_body(raw.substr(sep + 4));
        require(decoded.size() == 32 * 8 * 1024, "large stream must deliver exact 256 KiB payload");
        require(decoded.find_first_not_of('Z') == std::string::npos, "large stream content must be intact");
    }

    // 3. HEAD request to streaming route suppresses body and chunk framing.
    {
        auto client = connect_local(port);
        send_all(client.get(), "HEAD /stream/small HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto raw = read_to_close(client.get());
        const auto sep = raw.find("\r\n\r\n");
        require(sep != std::string::npos, "missing headers in HEAD stream");
        require(sep + 4 == raw.size(), "HEAD response must contain no body bytes");
        require(raw.find("Transfer-Encoding: chunked") == std::string::npos,
            "HEAD response must not send chunked body framing");
    }

    // 4. Producer failure after headers closes cleanly without emitting a second HTTP response.
    {
        auto client = connect_local(port);
        send_all(client.get(), "GET /stream/fail HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n");
        const auto raw = read_to_close(client.get());
        require(raw.find("HTTP/1.1 200 OK") != std::string::npos, "initial headers should have been sent");
        require(raw.find("HTTP/1.1 500") == std::string::npos, "must not inject second HTTP response after headers");
        require(raw.find("0\r\n\r\n") == std::string::npos, "failed stream must not emit clean terminator");
    }

    require(!server.stop(), "streaming test server should stop cleanly");
}

}

int main()
{
    try
    {
        test_chunk_helper_and_framing();
        test_cooperative_cancellation_and_grace_period();
        test_streaming_end_to_end();
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "All streaming and cooperative cancellation tests passed.\n";
    return 0;
}
