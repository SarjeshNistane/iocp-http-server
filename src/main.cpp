#include "http_server/router.hpp"
#include "http_server/server.hpp"

#include <atomic>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#include <psapi.h>
#include <tlhelp32.h>

namespace
{

std::atomic<http_server::Server*> active_server{nullptr};

std::filesystem::path web_directory()
{
    std::wstring executable_path(32768, L'\0');
    const DWORD path_length = GetModuleFileNameW(
        nullptr,
        executable_path.data(),
        static_cast<DWORD>(executable_path.size()));
    if (path_length == 0)
    {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "GetModuleFileNameW");
    }
    if (path_length >= executable_path.size())
    {
        throw std::length_error("The executable path is too long to locate web assets.");
    }

    executable_path.resize(path_length);
    return std::filesystem::path(executable_path).parent_path() / L"web";
}

// Optional asset load: the backend must run standalone (API-only) when the
// frontend has not been built — missing web/* must not abort startup.
std::optional<std::string> try_read_web_asset(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return std::nullopt;
    }

    const auto begin = std::istreambuf_iterator<char>(file);
    const std::istreambuf_iterator<char> end;
    std::string contents(begin, end);
    if (file.bad())
    {
        return std::nullopt;
    }
    return contents;
}

std::string json_escape(std::string_view value)
{
    constexpr char hex_digits[] = "0123456789abcdef";
    std::string escaped;
    escaped.reserve(value.size());
    for (const unsigned char character : value)
    {
        if (character == '"' || character == '\\')
        {
            escaped.push_back('\\');
            escaped.push_back(static_cast<char>(character));
        }
        else if (character < 0x20 || character >= 0x7f)
        {
            // Control and non-ASCII bytes: remote targets may carry arbitrary
            // bytes; \uXXXX keeps the JSON valid UTF-8 for strict parsers.
            escaped += "\\u00";
            escaped.push_back(hex_digits[character >> 4]);
            escaped.push_back(hex_digits[character & 0x0f]);
        }
        else
        {
            escaped.push_back(static_cast<char>(character));
        }
    }
    return escaped;
}

BOOL WINAPI console_control_handler(DWORD control_type)
{
    if (control_type == CTRL_C_EVENT
        || control_type == CTRL_BREAK_EVENT
        || control_type == CTRL_CLOSE_EVENT
        || control_type == CTRL_LOGOFF_EVENT
        || control_type == CTRL_SHUTDOWN_EVENT)
    {
        if (auto* server = active_server.load(std::memory_order_acquire))
        {
            server->request_stop();
        }
        return TRUE;
    }
    return FALSE;
}

struct ProcessSnapshot
{
    std::uint64_t cpu_time_ms{0};
    std::uint64_t working_set_bytes{0};
    std::uint64_t private_bytes{0};
    std::uint64_t peak_working_set_bytes{0};
    std::uint64_t handle_count{0};
    std::uint32_t thread_count{0};
};

std::uint64_t filetime_to_ms(const FILETIME& value) noexcept
{
    ULARGE_INTEGER combined{};
    combined.LowPart = value.dwLowDateTime;
    combined.HighPart = value.dwHighDateTime;
    return combined.QuadPart / 10000ULL; // 100-ns intervals -> milliseconds.
}

ProcessSnapshot collect_process_snapshot() noexcept
{
    ProcessSnapshot snapshot;
    FILETIME created{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exit, &kernel, &user) != FALSE)
    {
        snapshot.cpu_time_ms = filetime_to_ms(kernel) + filetime_to_ms(user);
    }

    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    if (GetProcessMemoryInfo(
            GetCurrentProcess(),
            reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
            sizeof(memory)) != FALSE)
    {
        snapshot.working_set_bytes = memory.WorkingSetSize;
        snapshot.private_bytes = memory.PrivateUsage;
        snapshot.peak_working_set_bytes = memory.PeakWorkingSetSize;
    }

    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles) != FALSE)
    {
        snapshot.handle_count = handles;
    }

    const HANDLE threads_snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (threads_snapshot != INVALID_HANDLE_VALUE)
    {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        const DWORD pid = GetCurrentProcessId();
        std::uint32_t count = 0;
        if (Thread32First(threads_snapshot, &entry) != FALSE)
        {
            do
            {
                if (entry.th32OwnerProcessID == pid)
                {
                    ++count;
                }
            } while (Thread32Next(threads_snapshot, &entry) != FALSE);
        }
        CloseHandle(threads_snapshot);
        snapshot.thread_count = count;
    }
    return snapshot;
}

// /api/status is polled constantly; the thread snapshot is a full-system
// scan. Cache for 250ms so concurrent polls share one collection.
ProcessSnapshot collect_process_snapshot_cached()
{
    static std::mutex cache_mutex;
    static ProcessSnapshot cached;
    static ULONGLONG cached_at_ms = 0;
    std::lock_guard lock(cache_mutex);
    const ULONGLONG now = GetTickCount64();
    if (cached_at_ms == 0 || now - cached_at_ms >= 250)
    {
        cached = collect_process_snapshot();
        cached_at_ms = now;
    }
    return cached;
}

bool parse_port(std::string_view text, std::uint16_t& port)
{
    unsigned int value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()
        || value == 0 || value > 65535)
    {
        return false;
    }
    port = static_cast<std::uint16_t>(value);
    return true;
}

}

int main(int argc, char** argv)
{
    if (argc > 2)
    {
        std::cerr << "Usage: http_server [port]\n";
        return 2;
    }

    http_server::ServerConfig config;
    if (argc == 2 && !parse_port(argv[1], config.port))
    {
        std::cerr << "Port must be an integer from 1 to 65535.\n";
        return 2;
    }

    try
    {
        const auto assets = web_directory();
        const auto page = try_read_web_asset(assets / L"index.html");
        const auto styles = try_read_web_asset(assets / L"app.css");
        const auto script = try_read_web_asset(assets / L"app.js");
        const auto favicon = try_read_web_asset(assets / L"favicon.svg");
        if (!page || !styles || !script || !favicon)
        {
            std::cerr << "Warning: frontend assets missing next to http_server.exe "
                         "(expected web/index.html, app.css, app.js, favicon.svg). "
                         "Running API-only; build the frontend with: "
                         "npm --prefix frontend run build\n";
        }

        http_server::Router router;
        if (page)
        {
            router.add_route(http_server::HttpMethod::Get, "/", [&page](const http_server::HttpRequest&)
            {
                return http_server::RouteResponse{*page, "text/html; charset=utf-8", "no-cache"};
            });
        }
        if (styles)
        {
            router.add_route(http_server::HttpMethod::Get, "/app.css", [&styles](const http_server::HttpRequest&)
            {
                return http_server::RouteResponse{*styles, "text/css; charset=utf-8", "no-cache"};
            });
        }
        if (script)
        {
            router.add_route(http_server::HttpMethod::Get, "/app.js", [&script](const http_server::HttpRequest&)
            {
                return http_server::RouteResponse{*script, "text/javascript; charset=utf-8", "no-cache"};
            });
        }
        if (favicon)
        {
            router.add_route(http_server::HttpMethod::Get, "/favicon.svg", [&favicon](const http_server::HttpRequest&)
            {
                return http_server::RouteResponse{*favicon, "image/svg+xml", "no-cache"};
            });
        }
        router.add_route(http_server::HttpMethod::Get, "/health", [](const http_server::HttpRequest&)
        {
            return http_server::RouteResponse{
                "{\"status\":\"ok\"}\n",
                "application/json; charset=utf-8"};
        });

        std::atomic<http_server::Server*> status_server{nullptr};
        router.add_route(
            http_server::HttpMethod::Get,
            "/api/status",
            [&status_server, &config](const http_server::HttpRequest&)
            {
                const auto* server = status_server.load(std::memory_order_acquire);
                const auto connections = server == nullptr ? 0 : server->active_connection_count();
                const auto metrics = server == nullptr
                    ? http_server::ServerMetricsSnapshot{}
                    : server->metrics_snapshot();
                const auto process = collect_process_snapshot_cached();
                std::ostringstream body;
                body << "{\"status\":\"ok\",\"activeConnections\":" << connections
                     << ",\"server\":{\"pid\":" << GetCurrentProcessId()
                     << ",\"bindAddress\":\"" << json_escape(config.bind_address)
                     << "\",\"port\":" << (server == nullptr ? config.port : server->port())
                     << ",\"workerCount\":" << (server == nullptr ? 0 : server->worker_count())
                     << ",\"acceptDepth\":" << (server == nullptr ? 0 : server->accept_depth())
                     << ",\"uptimeMs\":" << (server == nullptr ? 0 : server->uptime_ms())
                     << ",\"startedAtMs\":" << (server == nullptr ? 0 : server->started_at_unix_ms())
                     << "},\"process\":{\"cpuTimeMs\":" << process.cpu_time_ms
                     << ",\"workingSetBytes\":" << process.working_set_bytes
                     << ",\"privateBytes\":" << process.private_bytes
                     << ",\"peakWorkingSetBytes\":" << process.peak_working_set_bytes
                     << ",\"handleCount\":" << process.handle_count
                     << ",\"threadCount\":" << process.thread_count
                     << "},\"iocp\":{\"workerCount\":" << metrics.iocp.worker_count
                     << ",\"acceptDepth\":" << metrics.iocp.accept_depth
                     << ",\"completedOperations\":" << metrics.iocp.completed_operations
                     << ",\"pendingOperations\":" << metrics.iocp.pending_operations
                     << ",\"pendingReceives\":" << metrics.iocp.pending_receives
                     << ",\"pendingSends\":" << metrics.iocp.pending_sends
                     << "},\"executor\":{\"workerCount\":" << metrics.executor.worker_count
                     << ",\"activeWorkers\":" << metrics.executor.active_workers
                     << ",\"queueSize\":" << metrics.executor.queue_size
                     << ",\"queueCapacity\":" << metrics.executor.queue_capacity
                     << ",\"submittedTasks\":" << metrics.executor.submitted_tasks
                     << ",\"completedTasks\":" << metrics.executor.completed_tasks
                     << ",\"rejectedTasks\":" << metrics.executor.rejected_tasks
                     << ",\"canceledTasks\":" << metrics.executor.canceled_tasks
                     << ",\"avgQueueWaitUs\":" << metrics.executor.avg_queue_wait_us
                     << ",\"avgTaskDurationUs\":" << metrics.executor.avg_task_duration_us
                     << "},\"limits\":{\"maxConnections\":" << config.max_connections
                     << ",\"idleTimeoutMs\":" << config.idle_timeout_ms
                     << ",\"headerTimeoutMs\":" << config.header_timeout_ms
                     << ",\"bodyTimeoutMs\":" << config.body_timeout_ms
                     << ",\"maxRequestLineBytes\":" << config.parser_limits.max_request_line_bytes
                     << ",\"maxHeaderBytes\":" << config.parser_limits.max_header_bytes
                     << ",\"maxBodyBytes\":" << config.parser_limits.max_body_bytes
                     << "},\"metrics\":{\"requests\":" << metrics.requests
                     << ",\"errorResponses\":" << metrics.error_responses
                     << ",\"requestBodyBytes\":" << metrics.request_body_bytes
                     << ",\"responseBytesGenerated\":" << metrics.response_bytes_generated
                     << ",\"bytesReceived\":" << metrics.bytes_received
                     << ",\"bytesSent\":" << metrics.bytes_sent
                     << ",\"acceptedConnections\":" << metrics.accepted_connections
                     << ",\"connectionsRejected\":" << metrics.connections_rejected
                     << ",\"timeoutDisconnects\":" << metrics.timeout_disconnects
                     << ",\"routeTrackingDropped\":" << metrics.route_tracking_dropped
                     << ",\"latencyUs\":{\"avg\":" << metrics.latency.avg_us
                     << ",\"p50\":" << metrics.latency.p50_us
                     << ",\"p95\":" << metrics.latency.p95_us
                     << ",\"p99\":" << metrics.latency.p99_us
                     << ",\"samples\":" << metrics.latency.sample_count << "}"
                     << ",\"requestsByRoute\":{";
                bool first_route = true;
                for (const auto& [route, count] : metrics.requests_by_route)
                {
                    if (!first_route)
                    {
                        body << ',';
                    }
                    first_route = false;
                    body << '"' << json_escape(route) << "\":" << count;
                }
                body << "},\"responsesByStatus\":{";
                bool first_status = true;
                for (const auto& [status, count] : metrics.responses_by_status)
                {
                    if (!first_status)
                    {
                        body << ',';
                    }
                    first_status = false;
                    body << '"' << status << "\":" << count;
                }
                body << "}}}\n";
                return http_server::RouteResponse{
                    body.str(),
                    "application/json; charset=utf-8"};
        });
        router.add_route(
            http_server::HttpMethod::Get,
            "/api/events",
            [&status_server](const http_server::HttpRequest&)
            {
                const auto* server = status_server.load(std::memory_order_acquire);
                const auto metrics = server == nullptr
                    ? http_server::ServerMetricsSnapshot{}
                    : server->metrics_snapshot();
                std::ostringstream body;
                body << "{\"status\":\"ok\",\"events\":[";
                bool first = true;
                // Newest first so the dashboard can render the feed without reversing.
                for (auto it = metrics.recent_events.rbegin(); it != metrics.recent_events.rend(); ++it)
                {
                    if (!first)
                    {
                        body << ',';
                    }
                    first = false;
                    body << "{\"seq\":" << it->sequence
                         << ",\"timestampMs\":" << it->timestamp_ms
                         << ",\"method\":\"" << json_escape(it->method)
                         << "\",\"target\":\"" << json_escape(it->target)
                         << "\",\"status\":" << it->status
                         << ",\"requestBodyBytes\":" << it->request_body_bytes
                         << ",\"responseBytes\":" << it->response_bytes
                         << ",\"durationUs\":" << it->duration_us << '}';
                }
                body << "]}\n";
                return http_server::RouteResponse{
                    body.str(),
                    "application/json; charset=utf-8"};
        });
        router.add_route(
            http_server::HttpMethod::Get,
            "/api/connections",
            [&status_server](const http_server::HttpRequest&)
            {
                const auto* server = status_server.load(std::memory_order_acquire);
                const auto connections = server == nullptr
                    ? std::vector<http_server::ConnectionInfo>{}
                    : server->connections_snapshot();
                std::ostringstream body;
                body << "{\"status\":\"ok\",\"connections\":[";
                bool first = true;
                for (const auto& c : connections)
                {
                    if (!first)
                    {
                        body << ',';
                    }
                    first = false;
                    body << "{\"remoteEndpoint\":\"" << json_escape(c.remote_endpoint)
                         << "\",\"ageMs\":" << c.age_ms
                         << ",\"requestsServed\":" << c.requests_served
                         << ",\"bytesIn\":" << c.bytes_received
                         << ",\"bytesOut\":" << c.bytes_sent << '}';
                }
                body << "]}\n";
                return http_server::RouteResponse{
                    body.str(),
                    "application/json; charset=utf-8"};
        });
        router.add_route(http_server::HttpMethod::Post, "/echo", [](const http_server::HttpRequest& request)
        {
            return http_server::RouteResponse{request.body, "application/octet-stream"};
        });

        http_server::Server server(config, [&router](const http_server::HttpRequest& request)
        {
            return router.handle(request);
        });
        status_server.store(&server, std::memory_order_release);
        // Publish before registering: a Ctrl-C landing between registration
        // and store would otherwise be swallowed (TRUE) with no event set.
        active_server.store(&server, std::memory_order_release);
        if (!SetConsoleCtrlHandler(console_control_handler, TRUE))
        {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "SetConsoleCtrlHandler");
        }
        const auto error = server.run();
        active_server.store(nullptr, std::memory_order_release);
        status_server.store(nullptr, std::memory_order_release);
        SetConsoleCtrlHandler(console_control_handler, FALSE);
        if (error)
        {
            std::cerr << "HTTP server failed: " << error.message() << '\n';
            return 1;
        }
        std::cout << "HTTP server stopped cleanly.\n";
    }
    catch (const std::exception& exception)
    {
        active_server.store(nullptr, std::memory_order_release);
        SetConsoleCtrlHandler(console_control_handler, FALSE);
        std::cerr << "HTTP server startup failed: " << exception.what() << '\n';
        return 1;
    }
    return 0;
}
