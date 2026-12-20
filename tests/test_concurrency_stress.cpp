#include "http_server/router.hpp"
#include "http_server/server.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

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
    void close() noexcept
    {
        if (socket_ != INVALID_SOCKET)
        {
            closesocket(socket_);
            socket_ = INVALID_SOCKET;
        }
    }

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
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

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
    char buf[1024];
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

void test_pipelined_out_of_order_handlers_preserve_fifo()
{
    http_server::ServerConfig config;
    config.port = 0;
    config.worker_count = 2;
    config.accept_depth = 4;
    config.app_worker_count = 4;
    config.app_queue_capacity = 32;

    std::atomic_bool second_finished{false};
    http_server::Server server(config, [&](const http_server::HttpRequest& req) -> std::string
    {
        if (req.target == "/slow")
        {
            // Wait until /fast has finished (up to 1s) so handler completion is strictly out of order.
            for (int i = 0; i < 100 && !second_finished.load(std::memory_order_acquire); ++i)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: keep-alive\r\n\r\nFIRST";
        }
        if (req.target == "/fast")
        {
            second_finished.store(true, std::memory_order_release);
            return "HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nSECOND";
        }
        return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    });

    require(!server.start(), "pipelining test server should start");
    const auto port = server.port();

    auto client = connect_local(port);
    const std::string pipelined =
        "GET /slow HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n"
        "GET /fast HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    send_all(client.get(), pipelined);
    const auto response = read_to_close(client.get());

    const auto pos_first = response.find("FIRST");
    const auto pos_second = response.find("SECOND");
    require(pos_first != std::string::npos, "response must contain FIRST");
    require(pos_second != std::string::npos, "response must contain SECOND");
    require(pos_first < pos_second, "pipelined responses must be sent in strict FIFO order");
    require(second_finished.load(), "/fast handler should have finished before /slow returned");

    require(!server.stop(), "pipelining test server should stop cleanly");
}

void test_backpressure_returns_503()
{
    http_server::ServerConfig config;
    config.port = 0;
    config.worker_count = 2;
    config.accept_depth = 8;
    config.app_worker_count = 1;
    config.app_queue_capacity = 1;

    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool release = false;
    std::atomic_int entered{0};

    http_server::Server server(config, [&](const http_server::HttpRequest&) -> std::string
    {
        entered.fetch_add(1, std::memory_order_acq_rel);
        std::unique_lock lock(gate_mutex);
        gate_cv.wait_for(lock, std::chrono::milliseconds(500), [&] { return release; });
        return "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
    });

    require(!server.start(), "backpressure test server should start");
    const auto port = server.port();

    std::vector<SocketGuard> clients;
    for (int i = 0; i < 6; ++i)
    {
        clients.push_back(connect_local(port));
        send_all(clients.back().get(), "GET /busy HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    }

    // Give IOCP workers a moment to push requests into the 1-worker / 1-slot queue.
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    {
        std::lock_guard lock(gate_mutex);
        release = true;
    }
    gate_cv.notify_all();

    int count_200 = 0;
    int count_503 = 0;
    for (auto& c : clients)
    {
        const auto resp = read_to_close(c.get());
        if (resp.find("200 OK") != std::string::npos) ++count_200;
        if (resp.find("503 Service Unavailable") != std::string::npos) ++count_503;
    }

    const auto snap = server.metrics_snapshot();
    require(count_200 >= 1, "at least one request should succeed");
    require(count_503 >= 1, "at least one request should receive 503 under queue saturation");
    require(snap.executor.rejected_tasks >= 1, "executor should record rejected tasks");

    require(!server.stop(), "backpressure test server should stop cleanly");
}

void test_idle_and_header_timeouts()
{
    http_server::ServerConfig config;
    config.port = 0;
    config.worker_count = 2;
    config.accept_depth = 4;
    config.app_worker_count = 2;
    config.app_queue_capacity = 16;
    config.idle_timeout_ms = 180;
    config.header_timeout_ms = 180;
    config.body_timeout_ms = 180;
    config.timeout_sweep_interval_ms = 40;

    http_server::Server server(config, [](const http_server::HttpRequest&) -> std::string
    {
        return "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: keep-alive\r\n\r\nOK";
    });

    require(!server.start(), "timeout test server should start");
    const auto port = server.port();

    // Idle client: connects and sends nothing.
    auto idle_client = connect_local(port, 2000);
    // Slow-header client: sends partial request line and stalls.
    auto slow_client = connect_local(port, 2000);
    send_all(slow_client.get(), "GET /health HTTP/1.1\r\nHo");

    // Both connections should be closed by the server reaper well before 2s.
    const auto idle_out = read_to_close(idle_client.get());
    const auto slow_out = read_to_close(slow_client.get());
    static_cast<void>(idle_out);
    static_cast<void>(slow_out);

    const auto snap = server.metrics_snapshot();
    require(snap.timeout_disconnects >= 2, "server should record timeout disconnects for idle and slow clients");

    require(!server.stop(), "timeout test server should stop cleanly");
}

void test_concurrent_churn_and_metrics()
{
    http_server::ServerConfig config;
    config.port = 0;
    config.worker_count = 4;
    config.accept_depth = 16;
    config.app_worker_count = 4;
    config.app_queue_capacity = 128;

    http_server::Router router;
    router.add_route(http_server::HttpMethod::Get, "/health", [](const http_server::HttpRequest&)
    {
        return http_server::RouteResponse{"{\"status\":\"ok\"}\n", "application/json"};
    });

    http_server::Server server(config, [&router](const http_server::HttpRequest& req)
    {
        return router.handle(req);
    });
    require(!server.start(), "churn test server should start");
    const auto port = server.port();

    constexpr int thread_count = 6;
    constexpr int reqs_per_thread = 15;
    std::atomic_int ok_count{0};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (int t = 0; t < thread_count; ++t)
    {
        threads.emplace_back([&, port]
        {
            for (int i = 0; i < reqs_per_thread; ++i)
            {
                auto sock = connect_local(port);
                send_all(sock.get(), "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
                const auto resp = read_to_close(sock.get());
                if (resp.find("200 OK") != std::string::npos
                    && resp.find("{\"status\":\"ok\"}") != std::string::npos)
                {
                    ok_count.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& th : threads)
    {
        th.join();
    }

    const int expected = thread_count * reqs_per_thread;
    require(ok_count.load() == expected, "all concurrent churn requests should succeed");

    const auto snap = server.metrics_snapshot();
    require(snap.requests == static_cast<std::uint64_t>(expected), "request counter must match");
    require(snap.accepted_connections >= static_cast<std::uint64_t>(expected), "accepted connections must match");
    require(snap.bytes_received > 0, "bytes_received must be tracked");
    require(snap.bytes_sent > 0, "bytes_sent must be tracked");
    require(snap.iocp.completed_operations > 0, "IOCP completed operations must be tracked");
    require(snap.executor.completed_tasks == static_cast<std::uint64_t>(expected),
        "executor completed_tasks must match request count");
    require(snap.latency.sample_count > 0, "latency ring buffer must contain samples");

    require(!server.stop(), "churn test server should stop cleanly");
}

}

int main()
{
    try
    {
        test_pipelined_out_of_order_handlers_preserve_fifo();
        test_backpressure_returns_503();
        test_idle_and_header_timeouts();
        test_concurrent_churn_and_metrics();
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "All concurrency, ordering, backpressure, timeout, and churn tests passed.\n";
    return 0;
}
