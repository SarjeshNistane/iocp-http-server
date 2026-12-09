#include "http_server/router.hpp"
#include "http_server/server.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <ws2tcpip.h>

namespace
{

class SocketGuard
{
public:
    explicit SocketGuard(SOCKET socket)
        : socket_(socket)
    {
    }

    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;

    SocketGuard(SocketGuard&& other) noexcept
        : socket_(std::exchange(other.socket_, INVALID_SOCKET))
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

private:
    SOCKET socket_;
};

SocketGuard connect_to_server(std::uint16_t port)
{
    const SOCKET socket = WSASocketW(
        AF_INET,
        SOCK_STREAM,
        IPPROTO_TCP,
        nullptr,
        0,
        WSA_FLAG_OVERLAPPED);
    if (socket == INVALID_SOCKET)
    {
        throw std::system_error(WSAGetLastError(), std::system_category(), "create test socket");
    }

    SocketGuard guard(socket);
    DWORD timeout = 5000;
    if (setsockopt(
            socket,
            SOL_SOCKET,
            SO_RCVTIMEO,
            reinterpret_cast<const char*>(&timeout),
            sizeof(timeout)) == SOCKET_ERROR)
    {
        throw std::system_error(WSAGetLastError(), std::system_category(), "set receive timeout");
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    InetPtonA(AF_INET, "127.0.0.1", &address.sin_addr);
    if (connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
    {
        throw std::system_error(WSAGetLastError(), std::system_category(), "connect test socket");
    }
    return guard;
}

std::string read_to_close(SOCKET socket)
{
    std::string response;
    char buffer[1024];
    for (;;)
    {
        const int received = recv(socket, buffer, sizeof(buffer), 0);
        if (received == 0)
        {
            return response;
        }
        if (received == SOCKET_ERROR)
        {
            throw std::system_error(WSAGetLastError(), std::system_category(), "receive test response");
        }
        response.append(buffer, static_cast<std::size_t>(received));
    }
}

void send_all(SOCKET socket, std::string_view request)
{
    std::size_t sent = 0;
    while (sent < request.size())
    {
        const int result = send(
            socket,
            request.data() + sent,
            static_cast<int>(request.size() - sent),
            0);
        if (result == SOCKET_ERROR)
        {
            throw std::system_error(WSAGetLastError(), std::system_category(), "send test request");
        }
        sent += static_cast<std::size_t>(result);
    }
}

}

int main()
{
    try
    {
        http_server::Router router;
        router.add_route(http_server::HttpMethod::Get, "/health", [](const http_server::HttpRequest&)
        {
            return http_server::RouteResponse{"{\"status\":\"ok\"}\n", "application/json"};
        });
        router.add_route(http_server::HttpMethod::Post, "/echo", [](const http_server::HttpRequest& request)
        {
            return http_server::RouteResponse{request.body, "application/octet-stream"};
        });

        http_server::ServerConfig config;
        config.port = 0;
        config.worker_count = 2;
        config.accept_depth = 2;
        http_server::Server server(config, [&router](const http_server::HttpRequest& request)
        {
            return router.handle(request);
        });

        if (const auto error = server.start())
        {
            throw std::system_error(error, "start test HTTP server");
        }

        auto client = connect_to_server(server.port());
        send_all(
            client.get(),
            "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto response = read_to_close(client.get());
        if (response.find("HTTP/1.1 200 OK\r\n") == std::string::npos
            || response.find("{\"status\":\"ok\"}\n") == std::string::npos)
        {
            throw std::runtime_error("Server did not return the expected health response.");
        }
        const auto close_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (server.active_connection_count() != 0
            && std::chrono::steady_clock::now() < close_deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (server.active_connection_count() != 0)
        {
            throw std::runtime_error("Server did not reclaim the closed HTTP connection.");
        }

        auto echo_client = connect_to_server(server.port());
        send_all(
            echo_client.get(),
            "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n"
            "Connection: close\r\n\r\ntest");
        const auto echo_response = read_to_close(echo_client.get());
        if (echo_response.find("HTTP/1.1 200 OK\r\n") == std::string::npos
            || echo_response.find("Content-Length: 4\r\n") == std::string::npos
            || echo_response.substr(echo_response.size() - 4) != "test")
        {
            throw std::runtime_error("Server did not echo the complete POST body.");
        }

        const std::string large_body(1024 * 1024, 'x');
        auto large_echo_client = connect_to_server(server.port());
        std::string large_request =
            "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: "
            + std::to_string(large_body.size())
            + "\r\nConnection: close\r\n\r\n";
        large_request += large_body;
        send_all(large_echo_client.get(), large_request);
        const auto large_echo_response = read_to_close(large_echo_client.get());
        const auto large_body_start = large_echo_response.find("\r\n\r\n");
        if (large_echo_response.find("HTTP/1.1 200 OK\r\n") == std::string::npos
            || large_echo_response.find(
                   "Content-Length: " + std::to_string(large_body.size()) + "\r\n")
                == std::string::npos
            || large_body_start == std::string::npos
            || large_echo_response.substr(large_body_start + 4) != large_body)
        {
            throw std::runtime_error("Server did not echo the maximum configured request body.");
        }

        auto missing_client = connect_to_server(server.port());
        send_all(
            missing_client.get(),
            "GET /missing HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto missing_response = read_to_close(missing_client.get());
        if (missing_response.find("HTTP/1.1 404 Not Found\r\n") == std::string::npos)
        {
            throw std::runtime_error("Server did not return 404 for an unknown route.");
        }

        const auto metrics = server.metrics_snapshot();
        if (metrics.requests != 4
            || metrics.error_responses != 1
            || metrics.request_body_bytes != large_body.size() + 4
            || metrics.response_bytes_generated <= large_body.size()
            || metrics.requests_by_route.at("/health") != 1
            || metrics.requests_by_route.at("/echo") != 2
            || metrics.requests_by_route.at("/missing") != 1)
        {
            throw std::runtime_error("Server request telemetry did not match completed test requests.");
        }

        // Query strings must not break route matching.
        auto query_client = connect_to_server(server.port());
        send_all(
            query_client.get(),
            "GET /health?probe=1 HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        const auto query_response = read_to_close(query_client.get());
        if (query_response.find("HTTP/1.1 200 OK\r\n") == std::string::npos)
        {
            throw std::runtime_error("Query string broke route matching for /health?probe=1.");
        }

        // Wrong method on a known path is 405 with Allow, not 404.
        auto method_client = connect_to_server(server.port());
        send_all(
            method_client.get(),
            "POST /health HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        const auto method_response = read_to_close(method_client.get());
        if (method_response.find("HTTP/1.1 405 Method Not Allowed\r\n") == std::string::npos
            || method_response.find("\r\nAllow:") == std::string::npos
            || method_response.find("GET") == std::string::npos)
        {
            throw std::runtime_error("Wrong-method request did not return 405 with Allow.");
        }

        auto idle_client = connect_to_server(server.port());
        const auto accept_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (server.active_connection_count() == 0
            && std::chrono::steady_clock::now() < accept_deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (server.active_connection_count() != 1)
        {
            throw std::runtime_error("Server did not register the idle keep-alive connection.");
        }

        if (const auto error = server.stop())
        {
            throw std::system_error(error, "stop test HTTP server");
        }
        if (server.active_connection_count() != 0)
        {
            throw std::runtime_error("Server retained active connections after shutdown.");
        }
        if (server.stop())
        {
            throw std::runtime_error("Server shutdown should be idempotent.");
        }

        http_server::Server run_server(config, [](const http_server::HttpRequest&)
        {
            return std::string("HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        });
        std::error_code run_error;
        std::thread runner([&]
        {
            run_error = run_server.run();
        });
        const auto run_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (run_server.port() == 0 && std::chrono::steady_clock::now() < run_deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        run_server.request_stop();
        runner.join();
        if (run_error)
        {
            throw std::system_error(run_error, "run server until shutdown request");
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "HTTP server AcceptEx and shutdown integration passed.\n";
    return 0;
}
