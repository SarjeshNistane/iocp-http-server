#include "http_server/http_parser.hpp"
#include "http_server/router.hpp"
#include "http_server/streaming.hpp"
#include "http_server/task_executor.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{

std::atomic_bool g_stop_requested{false};
std::atomic_int g_wakeup_fd{-1};

void handle_signal(int) noexcept
{
    g_stop_requested.store(true, std::memory_order_release);
    const int wfd = g_wakeup_fd.load(std::memory_order_acquire);
    if (wfd >= 0)
    {
        const std::uint64_t one = 1;
        const auto ignored = ::write(wfd, &one, sizeof(one));
        static_cast<void>(ignored);
    }
}

std::int64_t steady_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::int64_t unix_now_ms() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string json_escape(std::string_view value)
{
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(value.size());
    for (const unsigned char ch : value)
    {
        if (ch == '"' || ch == '\\')
        {
            out.push_back('\\');
            out.push_back(static_cast<char>(ch));
        }
        else if (ch < 0x20 || ch >= 0x7f)
        {
            out += "\\u00";
            out.push_back(hex[ch >> 4]);
            out.push_back(hex[ch & 0x0f]);
        }
        else
        {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string_view method_name(http_server::HttpMethod method) noexcept
{
    switch (method)
    {
    case http_server::HttpMethod::Get: return "GET";
    case http_server::HttpMethod::Head: return "HEAD";
    case http_server::HttpMethod::Post: return "POST";
    }
    return "UNKNOWN";
}

unsigned int response_status_code(std::string_view response) noexcept
{
    if (!response.starts_with("HTTP/")) return 0;
    const auto sp = response.find(' ');
    if (sp == std::string_view::npos || sp + 4 > response.size()) return 0;
    unsigned int status = 0;
    for (std::size_t i = 0; i < 3; ++i)
    {
        const char c = response[sp + 1 + i];
        if (c < '0' || c > '9') return 0;
        status = status * 10 + static_cast<unsigned int>(c - '0');
    }
    return status;
}

std::string inject_cors_headers(std::string response)
{
    const auto header_end = response.find("\r\n\r\n");
    if (header_end == std::string::npos) return response;
    constexpr std::string_view cors =
        "\r\nAccess-Control-Allow-Origin: *"
        "\r\nAccess-Control-Allow-Methods: GET, HEAD, POST, OPTIONS"
        "\r\nAccess-Control-Allow-Headers: Content-Type";
    response.insert(header_end, cors);
    return response;
}

std::string make_error_response(unsigned int status, std::string_view reason)
{
    return "HTTP/1.1 " + std::to_string(status) + " " + std::string(reason)
        + "\r\nConnection: close\r\nContent-Length: 0"
        + "\r\nAccess-Control-Allow-Origin: *\r\n\r\n";
}

std::optional<std::string> try_read_asset(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::string contents(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    if (file.bad()) return std::nullopt;
    return contents;
}

std::filesystem::path web_directory()
{
    std::array<char, 4096> buf{};
    const ssize_t len = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1);
    if (len > 0)
    {
        buf[static_cast<std::size_t>(len)] = '\0';
        return std::filesystem::path(buf.data()).parent_path() / "web";
    }
    return std::filesystem::current_path() / "web";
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

ProcessSnapshot collect_process_snapshot() noexcept
{
    ProcessSnapshot snap;
    // CPU time from /proc/self/stat (fields 14=utime, 15=stime in clock ticks).
    if (std::ifstream stat_file("/proc/self/stat"); stat_file)
    {
        std::string line;
        if (std::getline(stat_file, line))
        {
            const auto close_paren = line.rfind(')');
            if (close_paren != std::string::npos && close_paren + 2 < line.size())
            {
                std::istringstream iss(line.substr(close_paren + 2));
                std::string tok;
                std::uint64_t utime = 0;
                std::uint64_t stime = 0;
                // Field 3 is first token after ')'. utime is 14 -> index 11, stime is 15 -> index 12.
                for (int idx = 0; idx <= 12 && (iss >> tok); ++idx)
                {
                    if (idx == 11) std::from_chars(tok.data(), tok.data() + tok.size(), utime);
                    if (idx == 12) std::from_chars(tok.data(), tok.data() + tok.size(), stime);
                }
                const long ticks = ::sysconf(_SC_CLK_TCK);
                if (ticks > 0)
                {
                    snap.cpu_time_ms = ((utime + stime) * 1000ULL) / static_cast<std::uint64_t>(ticks);
                }
            }
        }
    }

    // Memory & threads from /proc/self/status.
    if (std::ifstream status_file("/proc/self/status"); status_file)
    {
        std::string key;
        std::string line;
        while (std::getline(status_file, line))
        {
            std::istringstream iss(line);
            if (!(iss >> key)) continue;
            std::uint64_t val = 0;
            if (!(iss >> val)) continue;
            if (key == "VmRSS:") snap.working_set_bytes = val * 1024ULL;
            else if (key == "VmHWM:") snap.peak_working_set_bytes = val * 1024ULL;
            else if (key == "VmData:") snap.private_bytes = val * 1024ULL;
            else if (key == "Threads:") snap.thread_count = static_cast<std::uint32_t>(val);
        }
    }

    // Open file descriptors from /proc/self/fd.
    if (DIR* dir = ::opendir("/proc/self/fd"); dir != nullptr)
    {
        std::uint64_t count = 0;
        while (dirent* ent = ::readdir(dir))
        {
            if (ent->d_name[0] != '.') ++count;
        }
        ::closedir(dir);
        snap.handle_count = count;
    }
    return snap;
}

ProcessSnapshot collect_process_snapshot_cached()
{
    static std::mutex cache_mutex;
    static ProcessSnapshot cached;
    static std::int64_t cached_at_ms = 0;
    std::lock_guard lock(cache_mutex);
    const auto now = steady_now_ms();
    if (cached_at_ms == 0 || now - cached_at_ms >= 250)
    {
        cached = collect_process_snapshot();
        cached_at_ms = now;
    }
    return cached;
}

struct RequestEvent
{
    std::uint64_t sequence{0};
    std::int64_t timestamp_ms{0};
    std::string method;
    std::string target;
    std::uint32_t status{0};
    std::uint64_t request_body_bytes{0};
    std::uint64_t response_bytes{0};
    std::uint64_t duration_us{0};
};

std::uint64_t percentile_sorted(const std::vector<std::uint64_t>& sorted, double p) noexcept
{
    if (sorted.empty()) return 0;
    const auto idx = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
    return sorted[std::min(idx, sorted.size() - 1)];
}

struct ServerMetrics
{
    static constexpr std::size_t latency_cap = 512;
    static constexpr std::size_t max_events = 120;
    static constexpr std::size_t max_routes = 64;

    std::mutex mutex;
    std::uint64_t requests{0};
    std::uint64_t error_responses{0};
    std::uint64_t request_body_bytes{0};
    std::uint64_t response_bytes_generated{0};
    std::uint64_t route_tracking_dropped{0};
    std::uint64_t next_seq{1};
    std::map<std::string, std::uint64_t, std::less<>> requests_by_route;
    std::map<std::uint32_t, std::uint64_t> responses_by_status;
    std::deque<RequestEvent> recent_events;
    std::array<std::uint64_t, latency_cap> latency_samples{};
    std::size_t latency_count{0};
    std::size_t latency_cursor{0};

    std::atomic<std::uint64_t> bytes_received{0};
    std::atomic<std::uint64_t> bytes_sent{0};
    std::atomic<std::uint64_t> accepted_connections{0};
    std::atomic<std::uint64_t> connections_rejected{0};
    std::atomic<std::uint64_t> timeout_disconnects{0};
    std::atomic<std::uint64_t> completed_epoll_events{0};
    std::atomic<std::size_t> pending_sends{0};

    void record(
        const http_server::HttpRequest& req,
        std::string_view resp,
        std::uint64_t duration_us) noexcept
    {
        std::lock_guard lock(mutex);
        ++requests;
        request_body_bytes += req.body.size();
        response_bytes_generated += resp.size();
        latency_samples[latency_cursor] = duration_us;
        latency_cursor = (latency_cursor + 1) % latency_cap;
        if (latency_count < latency_cap) ++latency_count;

        const auto status = response_status_code(resp);
        if (status >= 400) ++error_responses;
        if (status != 0) ++responses_by_status[status];

        RequestEvent ev;
        ev.sequence = next_seq++;
        ev.timestamp_ms = unix_now_ms();
        ev.method = std::string(method_name(req.method));
        ev.target = req.target.size() > 256 ? std::string("<long-target>") : req.target;
        ev.status = status;
        ev.request_body_bytes = req.body.size();
        ev.response_bytes = resp.size();
        ev.duration_us = duration_us;
        recent_events.push_back(std::move(ev));
        while (recent_events.size() > max_events) recent_events.pop_front();

        std::string_view route = req.target;
        if (const auto q = route.find('?'); q != std::string_view::npos) route = route.substr(0, q);
        if (route.empty()) route = "/";
        if (route.size() > 256) route = "<long-target>";
        if (auto it = requests_by_route.find(route); it != requests_by_route.end())
        {
            ++it->second;
        }
        else if (requests_by_route.size() < max_routes - 1)
        {
            requests_by_route.emplace(std::string(route), 1);
        }
        else
        {
            ++requests_by_route["<other>"];
            ++route_tracking_dropped;
        }
    }
};

struct EpollConnection
{
    int fd{-1};
    std::string remote_endpoint;
    std::int64_t created_steady_ms{0};
    std::atomic<std::int64_t> last_activity_ms{0};
    std::atomic<std::uint64_t> requests_served{0};
    std::atomic<std::uint64_t> bytes_in{0};
    std::atomic<std::uint64_t> bytes_out{0};
    std::atomic<std::size_t> in_flight{0};
    std::atomic_bool closed{false};

    http_server::HttpParser parser;
    std::mutex order_mutex;
    std::uint64_t next_request_seq{0};
    std::uint64_t next_response_seq{0};
    bool close_scheduled{false};
    struct OrderedResp
    {
        std::string data;
        bool close_after{false};
    };
    std::map<std::uint64_t, OrderedResp> pending_responses;

    std::mutex write_mutex;
    std::deque<std::string> write_queue;
    std::size_t write_offset{0};
    std::size_t queued_bytes{0};
    bool close_after_flush{false};
    bool write_armed{false};

    explicit EpollConnection(int socket_fd, std::string endpoint, http_server::HttpParserLimits limits)
        : fd(socket_fd),
          remote_endpoint(std::move(endpoint)),
          created_steady_ms(steady_now_ms()),
          parser(limits)
    {
        last_activity_ms.store(created_steady_ms, std::memory_order_release);
    }
};

bool parse_port(std::string_view text, std::uint16_t& port)
{
    unsigned int val = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), val);
    if (res.ec != std::errc{} || res.ptr != text.data() + text.size() || val == 0 || val > 65535)
    {
        return false;
    }
    port = static_cast<std::uint16_t>(val);
    return true;
}

}

int main(int argc, char** argv)
{
    std::string bind_address = "127.0.0.1";
    std::uint16_t port = 8080;

    if (const char* env_port = std::getenv("PORT"); env_port != nullptr && env_port[0] != '\0')
    {
        if (!parse_port(env_port, port))
        {
            std::cerr << "Invalid PORT env var.\n";
            return 2;
        }
        bind_address = "0.0.0.0";
    }
    if (const char* env_bind = std::getenv("BIND_ADDRESS"); env_bind != nullptr && env_bind[0] != '\0')
    {
        bind_address = env_bind;
    }
    if (argc == 2 && !parse_port(argv[1], port))
    {
        std::cerr << "Usage: http_server [port]\n";
        return 2;
    }
    if (argc > 2)
    {
        std::cerr << "Usage: http_server [port]\n";
        return 2;
    }

    constexpr std::size_t max_connections = 4096;
    constexpr std::size_t max_queued_output_bytes = 2 * 1024 * 1024;
    constexpr std::uint64_t idle_timeout_ms = 30000;
    const auto hw = std::thread::hardware_concurrency();
    const std::size_t app_workers = std::clamp<std::size_t>(hw == 0 ? 4 : hw, 2, 16);
    constexpr std::size_t app_queue_capacity = 1024;
    http_server::HttpParserLimits parser_limits;

    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    const int epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd < 0)
    {
        std::cerr << "epoll_create1 failed: " << std::strerror(errno) << '\n';
        return 1;
    }
    const int wakeup_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wakeup_fd < 0)
    {
        std::cerr << "eventfd failed: " << std::strerror(errno) << '\n';
        ::close(epoll_fd);
        return 1;
    }
    g_wakeup_fd.store(wakeup_fd, std::memory_order_release);

    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
    if (listener < 0)
    {
        std::cerr << "socket failed: " << std::strerror(errno) << '\n';
        ::close(wakeup_fd);
        ::close(epoll_fd);
        return 1;
    }
    int reuse = 1;
    ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, bind_address.c_str(), &addr.sin_addr) != 1)
    {
        std::cerr << "Invalid bind address: " << bind_address << '\n';
        ::close(listener);
        ::close(wakeup_fd);
        ::close(epoll_fd);
        return 2;
    }
    if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0
        || ::listen(listener, SOMAXCONN) != 0)
    {
        std::cerr << "bind/listen failed: " << std::strerror(errno) << '\n';
        ::close(listener);
        ::close(wakeup_fd);
        ::close(epoll_fd);
        return 1;
    }

    auto epoll_add = [epoll_fd](int fd, std::uint32_t events)
    {
        epoll_event ev{};
        ev.events = events;
        ev.data.fd = fd;
        return ::epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) == 0;
    };
    auto epoll_mod = [epoll_fd](int fd, std::uint32_t events)
    {
        epoll_event ev{};
        ev.events = events;
        ev.data.fd = fd;
        return ::epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &ev) == 0;
    };

    if (!epoll_add(listener, EPOLLIN) || !epoll_add(wakeup_fd, EPOLLIN))
    {
        std::cerr << "epoll_ctl add failed: " << std::strerror(errno) << '\n';
        ::close(listener);
        ::close(wakeup_fd);
        ::close(epoll_fd);
        return 1;
    }

    const auto start_steady = steady_now_ms();
    const auto start_unix = unix_now_ms();
    ServerMetrics metrics;
    http_server::TaskExecutor executor(app_workers, app_queue_capacity);

    std::mutex conns_mutex;
    std::unordered_map<int, std::shared_ptr<EpollConnection>> connections;

    const auto assets = web_directory();
    const auto page = try_read_asset(assets / "index.html");
    const auto styles = try_read_asset(assets / "app.css");
    const auto script = try_read_asset(assets / "app.js");
    const auto favicon = try_read_asset(assets / "favicon.svg");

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
        return http_server::RouteResponse{"{\"status\":\"ok\"}\n", "application/json; charset=utf-8"};
    });
    router.add_route(http_server::HttpMethod::Post, "/echo", [](const http_server::HttpRequest& req)
    {
        return http_server::RouteResponse{req.body, "application/octet-stream"};
    });

    router.add_route(http_server::HttpMethod::Get, "/api/status", [&](const http_server::HttpRequest&)
    {
        const auto proc = collect_process_snapshot_cached();
        const auto exec_snap = executor.snapshot();
        std::size_t active_conns = 0;
        {
            std::lock_guard lock(conns_mutex);
            active_conns = connections.size();
        }
        std::uint64_t reqs = 0, errs = 0, req_b = 0, resp_b = 0, dropped = 0;
        std::uint64_t lat_avg = 0, lat_p50 = 0, lat_p95 = 0, lat_p99 = 0;
        std::size_t lat_count = 0;
        std::map<std::string, std::uint64_t, std::less<>> by_route;
        std::map<std::uint32_t, std::uint64_t> by_status;
        {
            std::lock_guard lock(metrics.mutex);
            reqs = metrics.requests;
            errs = metrics.error_responses;
            req_b = metrics.request_body_bytes;
            resp_b = metrics.response_bytes_generated;
            dropped = metrics.route_tracking_dropped;
            by_route = metrics.requests_by_route;
            by_status = metrics.responses_by_status;
            if (metrics.latency_count > 0)
            {
                std::vector<std::uint64_t> s(
                    metrics.latency_samples.begin(),
                    metrics.latency_samples.begin() + static_cast<std::ptrdiff_t>(metrics.latency_count));
                std::uint64_t sum = 0;
                for (auto v : s) sum += v;
                std::sort(s.begin(), s.end());
                lat_count = s.size();
                lat_avg = sum / lat_count;
                lat_p50 = percentile_sorted(s, 0.50);
                lat_p95 = percentile_sorted(s, 0.95);
                lat_p99 = percentile_sorted(s, 0.99);
            }
        }
        const auto now_s = steady_now_ms();
        const auto uptime = now_s > start_steady ? static_cast<std::uint64_t>(now_s - start_steady) : 0ULL;

        std::ostringstream body;
        body << "{\"status\":\"ok\",\"activeConnections\":" << active_conns
             << ",\"server\":{\"engine\":\"linux-epoll\",\"pid\":" << ::getpid()
             << ",\"bindAddress\":\"" << json_escape(bind_address)
             << "\",\"port\":" << port
             << ",\"workerCount\":" << exec_snap.worker_count << ",\"acceptDepth\":1"
             << ",\"uptimeMs\":" << uptime
             << ",\"startedAtMs\":" << start_unix
             << "},\"process\":{\"cpuTimeMs\":" << proc.cpu_time_ms
             << ",\"workingSetBytes\":" << proc.working_set_bytes
             << ",\"privateBytes\":" << proc.private_bytes
             << ",\"peakWorkingSetBytes\":" << proc.peak_working_set_bytes
             << ",\"handleCount\":" << proc.handle_count
             << ",\"threadCount\":" << proc.thread_count
             << "},\"iocp\":{\"workerCount\":1,\"acceptDepth\":1"
             << ",\"completedOperations\":" << metrics.completed_epoll_events.load(std::memory_order_relaxed)
             << ",\"pendingOperations\":" << active_conns
             << ",\"pendingReceives\":" << active_conns
             << ",\"pendingSends\":" << metrics.pending_sends.load(std::memory_order_relaxed)
             << "},\"executor\":{\"workerCount\":" << exec_snap.worker_count
             << ",\"activeWorkers\":" << exec_snap.active_workers
             << ",\"queueSize\":" << exec_snap.queue_size
             << ",\"queueCapacity\":" << exec_snap.queue_capacity
             << ",\"submittedTasks\":" << exec_snap.submitted_tasks
             << ",\"completedTasks\":" << exec_snap.completed_tasks
             << ",\"rejectedTasks\":" << exec_snap.rejected_tasks
             << ",\"canceledTasks\":" << exec_snap.canceled_tasks
             << ",\"avgQueueWaitUs\":" << exec_snap.avg_queue_wait_us
             << ",\"avgTaskDurationUs\":" << exec_snap.avg_task_duration_us
             << "},\"limits\":{\"maxConnections\":" << max_connections
             << ",\"idleTimeoutMs\":" << idle_timeout_ms
             << ",\"headerTimeoutMs\":10000,\"bodyTimeoutMs\":30000"
             << ",\"maxRequestLineBytes\":" << parser_limits.max_request_line_bytes
             << ",\"maxHeaderBytes\":" << parser_limits.max_header_bytes
             << ",\"maxBodyBytes\":" << parser_limits.max_body_bytes
             << "},\"metrics\":{\"requests\":" << reqs
             << ",\"errorResponses\":" << errs
             << ",\"requestBodyBytes\":" << req_b
             << ",\"responseBytesGenerated\":" << resp_b
             << ",\"bytesReceived\":" << metrics.bytes_received.load(std::memory_order_relaxed)
             << ",\"bytesSent\":" << metrics.bytes_sent.load(std::memory_order_relaxed)
             << ",\"acceptedConnections\":" << metrics.accepted_connections.load(std::memory_order_relaxed)
             << ",\"connectionsRejected\":" << metrics.connections_rejected.load(std::memory_order_relaxed)
             << ",\"timeoutDisconnects\":" << metrics.timeout_disconnects.load(std::memory_order_relaxed)
             << ",\"routeTrackingDropped\":" << dropped
             << ",\"latencyUs\":{\"avg\":" << lat_avg
             << ",\"p50\":" << lat_p50
             << ",\"p95\":" << lat_p95
             << ",\"p99\":" << lat_p99
             << ",\"samples\":" << lat_count << "}"
             << ",\"requestsByRoute\":{";
        bool first = true;
        for (const auto& [k, v] : by_route)
        {
            if (!first) body << ',';
            first = false;
            body << '"' << json_escape(k) << "\":" << v;
        }
        body << "},\"responsesByStatus\":{";
        first = true;
        for (const auto& [k, v] : by_status)
        {
            if (!first) body << ',';
            first = false;
            body << '"' << k << "\":" << v;
        }
        body << "}}}\n";
        return http_server::RouteResponse{body.str(), "application/json; charset=utf-8"};
    });

    router.add_route(http_server::HttpMethod::Get, "/api/events", [&](const http_server::HttpRequest&)
    {
        std::ostringstream body;
        body << "{\"status\":\"ok\",\"events\":[";
        bool first = true;
        std::lock_guard lock(metrics.mutex);
        for (auto it = metrics.recent_events.rbegin(); it != metrics.recent_events.rend(); ++it)
        {
            if (!first) body << ',';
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
        return http_server::RouteResponse{body.str(), "application/json; charset=utf-8"};
    });

    router.add_route(http_server::HttpMethod::Get, "/api/connections", [&](const http_server::HttpRequest&)
    {
        std::vector<std::shared_ptr<EpollConnection>> live;
        {
            std::lock_guard lock(conns_mutex);
            live.reserve(connections.size());
            for (const auto& [fd, c] : connections)
            {
                static_cast<void>(fd);
                live.push_back(c);
            }
        }
        const auto now_s = steady_now_ms();
        std::ostringstream body;
        body << "{\"status\":\"ok\",\"connections\":[";
        bool first = true;
        for (const auto& c : live)
        {
            if (!first) body << ',';
            first = false;
            const auto age = now_s > c->created_steady_ms
                ? static_cast<std::uint64_t>(now_s - c->created_steady_ms) : 0ULL;
            body << "{\"remoteEndpoint\":\"" << json_escape(c->remote_endpoint)
                 << "\",\"ageMs\":" << age
                 << ",\"requestsServed\":" << c->requests_served.load(std::memory_order_relaxed)
                 << ",\"bytesIn\":" << c->bytes_in.load(std::memory_order_relaxed)
                 << ",\"bytesOut\":" << c->bytes_out.load(std::memory_order_relaxed) << '}';
        }
        body << "]}\n";
        return http_server::RouteResponse{body.str(), "application/json; charset=utf-8"};
    });

    auto close_conn = [&](const std::shared_ptr<EpollConnection>& conn)
    {
        if (conn->closed.exchange(true, std::memory_order_acq_rel)) return;
        ::epoll_ctl(epoll_fd, EPOLL_CTL_DEL, conn->fd, nullptr);
        ::close(conn->fd);
        std::lock_guard lock(conns_mutex);
        connections.erase(conn->fd);
    };

    auto enqueue_write = [&](const std::shared_ptr<EpollConnection>& conn, std::string data, bool close_after)
    {
        bool need_arm = false;
        {
            std::lock_guard lock(conn->write_mutex);
            if (conn->closed.load(std::memory_order_acquire)) return;
            if (data.size() > max_queued_output_bytes - conn->queued_bytes)
            {
                close_conn(conn);
                return;
            }
            conn->queued_bytes += data.size();
            conn->write_queue.push_back(std::move(data));
            if (close_after) conn->close_after_flush = true;
            if (!conn->write_armed)
            {
                conn->write_armed = true;
                need_arm = true;
                metrics.pending_sends.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (need_arm)
        {
            epoll_mod(conn->fd, EPOLLIN | EPOLLOUT);
            const std::uint64_t one = 1;
            const auto ignored = ::write(wakeup_fd, &one, sizeof(one));
            static_cast<void>(ignored);
        }
    };

    auto complete_ordered = [&](const std::shared_ptr<EpollConnection>& conn, std::uint64_t seq, std::string resp, bool close_after)
    {
        std::vector<EpollConnection::OrderedResp> ready;
        {
            std::lock_guard lock(conn->order_mutex);
            if (conn->closed.load(std::memory_order_acquire) || seq < conn->next_response_seq) return;
            conn->pending_responses.emplace(seq, EpollConnection::OrderedResp{std::move(resp), close_after});
            while (!conn->close_scheduled)
            {
                auto it = conn->pending_responses.find(conn->next_response_seq);
                if (it == conn->pending_responses.end()) break;
                const bool should_close = it->second.close_after;
                ready.push_back(std::move(it->second));
                conn->pending_responses.erase(it);
                ++conn->next_response_seq;
                if (should_close)
                {
                    conn->close_scheduled = true;
                    conn->pending_responses.clear();
                    break;
                }
            }
        }
        for (auto& item : ready)
        {
            conn->requests_served.fetch_add(1, std::memory_order_relaxed);
            enqueue_write(conn, std::move(item.data), item.close_after);
        }
    };

    std::cout << "Listening on " << bind_address << ':' << port
              << " with Linux epoll + " << app_workers << " app workers.\n";

    std::array<epoll_event, 128> events{};
    char recv_buf[16384];
    std::int64_t last_sweep = steady_now_ms();

    while (!g_stop_requested.load(std::memory_order_acquire))
    {
        const int n = ::epoll_wait(epoll_fd, events.data(), static_cast<int>(events.size()), 250);
        if (n < 0)
        {
            if (errno == EINTR) continue;
            std::cerr << "epoll_wait failed: " << std::strerror(errno) << '\n';
            break;
        }

        for (int i = 0; i < n; ++i)
        {
            const int fd = events[static_cast<std::size_t>(i)].data.fd;
            const std::uint32_t ev = events[static_cast<std::size_t>(i)].events;
            metrics.completed_epoll_events.fetch_add(1, std::memory_order_relaxed);

            if (fd == wakeup_fd)
            {
                std::uint64_t drain = 0;
                while (::read(wakeup_fd, &drain, sizeof(drain)) > 0) {}
                continue;
            }
            if (fd == listener)
            {
                for (;;)
                {
                    sockaddr_in peer{};
                    socklen_t peer_len = sizeof(peer);
                    const int client_fd = ::accept4(
                        listener, reinterpret_cast<sockaddr*>(&peer), &peer_len,
                        SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (client_fd < 0) break;
                    int nodelay = 1;
                    ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

                    char ip_buf[INET_ADDRSTRLEN]{};
                    ::inet_ntop(AF_INET, &peer.sin_addr, ip_buf, sizeof(ip_buf));
                    std::string ep = std::string(ip_buf) + ":" + std::to_string(ntohs(peer.sin_port));

                    std::lock_guard lock(conns_mutex);
                    if (connections.size() >= max_connections)
                    {
                        metrics.connections_rejected.fetch_add(1, std::memory_order_relaxed);
                        ::close(client_fd);
                        continue;
                    }
                    auto conn = std::make_shared<EpollConnection>(client_fd, std::move(ep), parser_limits);
                    connections.emplace(client_fd, std::move(conn));
                    metrics.accepted_connections.fetch_add(1, std::memory_order_relaxed);
                    epoll_add(client_fd, EPOLLIN);
                }
                continue;
            }

            std::shared_ptr<EpollConnection> conn;
            {
                std::lock_guard lock(conns_mutex);
                auto it = connections.find(fd);
                if (it == connections.end()) continue;
                conn = it->second;
            }

            if (ev & (EPOLLERR | EPOLLHUP))
            {
                close_conn(conn);
                continue;
            }

            if (ev & EPOLLIN)
            {
                bool dead = false;
                for (;;)
                {
                    const ssize_t r = ::recv(fd, recv_buf, sizeof(recv_buf), 0);
                    if (r > 0)
                    {
                        conn->last_activity_ms.store(steady_now_ms(), std::memory_order_release);
                        conn->bytes_in.fetch_add(static_cast<std::uint64_t>(r), std::memory_order_relaxed);
                        metrics.bytes_received.fetch_add(static_cast<std::uint64_t>(r), std::memory_order_relaxed);
                        auto parsed = conn->parser.feed(std::string_view(recv_buf, static_cast<std::size_t>(r)));
                        for (auto& req : parsed.requests)
                        {
                            std::uint64_t seq = 0;
                            {
                                std::lock_guard lock(conn->order_mutex);
                                seq = conn->next_request_seq++;
                            }
                            conn->in_flight.fetch_add(1, std::memory_order_acq_rel);
                            const bool ok = executor.try_submit_cancellable(
                                [&, conn, req = std::move(req), seq](std::stop_token tok) mutable
                                {
                                    struct Guard
                                    {
                                        std::atomic<std::size_t>& c;
                                        ~Guard() { c.fetch_sub(1, std::memory_order_acq_rel); }
                                    } g{conn->in_flight};
                                    if (conn->closed.load(std::memory_order_acquire) || tok.stop_requested()) return;
                                    const auto t0 = std::chrono::steady_clock::now();
                                    std::string resp = inject_cors_headers(router.handle(req));
                                    const auto dur = static_cast<std::uint64_t>(
                                        std::chrono::duration_cast<std::chrono::microseconds>(
                                            std::chrono::steady_clock::now() - t0).count());
                                    metrics.record(req, resp, dur);
                                    complete_ordered(conn, seq, std::move(resp), !req.keep_alive);
                                });
                            if (!ok)
                            {
                                conn->in_flight.fetch_sub(1, std::memory_order_acq_rel);
                                complete_ordered(conn, seq, make_error_response(503, "Service Unavailable"), true);
                            }
                        }
                        if (parsed.error)
                        {
                            std::uint64_t seq = 0;
                            {
                                std::lock_guard lock(conn->order_mutex);
                                seq = conn->next_request_seq++;
                            }
                            complete_ordered(
                                conn, seq,
                                make_error_response(static_cast<unsigned int>(*parsed.error), "Bad Request"),
                                true);
                            break;
                        }
                    }
                    else if (r == 0)
                    {
                        dead = true;
                        break;
                    }
                    else
                    {
                        if (errno != EAGAIN && errno != EWOULDBLOCK) dead = true;
                        break;
                    }
                }
                if (dead)
                {
                    close_conn(conn);
                    continue;
                }
            }

            if ((ev & EPOLLOUT) && !conn->closed.load(std::memory_order_acquire))
            {
                bool should_close = false;
                bool disarm = false;
                {
                    std::lock_guard lock(conn->write_mutex);
                    while (!conn->write_queue.empty())
                    {
                        const auto& front = conn->write_queue.front();
                        const ssize_t s = ::send(
                            fd, front.data() + conn->write_offset,
                            front.size() - conn->write_offset, MSG_NOSIGNAL);
                        if (s > 0)
                        {
                            conn->last_activity_ms.store(steady_now_ms(), std::memory_order_release);
                            conn->bytes_out.fetch_add(static_cast<std::uint64_t>(s), std::memory_order_relaxed);
                            metrics.bytes_sent.fetch_add(static_cast<std::uint64_t>(s), std::memory_order_relaxed);
                            conn->write_offset += static_cast<std::size_t>(s);
                            conn->queued_bytes -= static_cast<std::size_t>(s);
                            if (conn->write_offset == front.size())
                            {
                                conn->write_queue.pop_front();
                                conn->write_offset = 0;
                            }
                        }
                        else if (s < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                        {
                            break;
                        }
                        else
                        {
                            should_close = true;
                            break;
                        }
                    }
                    if (!should_close && conn->write_queue.empty())
                    {
                        if (conn->close_after_flush) should_close = true;
                        if (conn->write_armed)
                        {
                            conn->write_armed = false;
                            disarm = true;
                            metrics.pending_sends.fetch_sub(1, std::memory_order_relaxed);
                        }
                    }
                }
                if (should_close) close_conn(conn);
                else if (disarm) epoll_mod(fd, EPOLLIN);
            }
        }

        const auto now_s = steady_now_ms();
        if (now_s - last_sweep >= 500)
        {
            last_sweep = now_s;
            std::vector<std::shared_ptr<EpollConnection>> expired;
            {
                std::lock_guard lock(conns_mutex);
                for (const auto& [fd, c] : connections)
                {
                    static_cast<void>(fd);
                    if (c->in_flight.load(std::memory_order_acquire) == 0
                        && now_s - c->last_activity_ms.load(std::memory_order_acquire) >= static_cast<std::int64_t>(idle_timeout_ms))
                    {
                        expired.push_back(c);
                    }
                }
            }
            for (const auto& c : expired)
            {
                metrics.timeout_disconnects.fetch_add(1, std::memory_order_relaxed);
                close_conn(c);
            }
        }
    }

    ::close(listener);
    {
        std::vector<std::shared_ptr<EpollConnection>> all;
        {
            std::lock_guard lock(conns_mutex);
            for (const auto& [fd, c] : connections)
            {
                static_cast<void>(fd);
                all.push_back(c);
            }
        }
        for (const auto& c : all) close_conn(c);
    }
    executor.stop(false, std::chrono::milliseconds(5000));
    ::close(wakeup_fd);
    ::close(epoll_fd);
    std::cout << "HTTP server (Linux epoll) stopped cleanly.\n";
    return 0;
}
