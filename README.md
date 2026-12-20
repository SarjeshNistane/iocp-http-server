# Windows IOCP HTTP/1.1 Server & Live Operations Console

[![CI](https://github.com/SarjeshNistane/iocp-http-server/actions/workflows/ci.yml/badge.svg)](https://github.com/SarjeshNistane/iocp-http-server/actions/workflows/ci.yml)
[![Live demo](https://github.com/SarjeshNistane/iocp-http-server/actions/workflows/pages.yml/badge.svg)](https://sarjeshNistane.github.io/iocp-http-server/)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![C++20](https://img.shields.io/badge/-C%2B%2B20-00599C?logo=cplusplus&logoColor=white)
![Windows](https://img.shields.io/badge/platform-Windows-0078D6?logo=windows&logoColor=white)
![Zero backend dependencies](https://img.shields.io/badge/backend%20dependencies-zero-brightgreen)

A modern, zero-dependency **C++20 asynchronous HTTP/1.1 server** built natively on
**Windows I/O Completion Ports (IOCP)** and WinSock2 — paired with a **live operations
console** (React + Vite) served directly from the same process, so you can watch
requests, memory, CPU, and errors update in real time while you `curl` it.

**▶ [Live demo on GitHub Pages](https://sarjeshNistane.github.io/iocp-http-server/)** ·
[Features](#features) · [Quick start](#quick-start) · [API](#api-endpoints) ·
[Architecture](#architecture) · [Load testing](#load-testing) ·
[Contributing](CONTRIBUTING.md)

> [!NOTE]
> The GitHub Pages demo runs in **Demo Simulation Mode**: the console there is
> static, so its data is simulated and labelled as such. Run the server locally
> (below) and the same console connects to the real C++ backend.

---

## Features

- **Native IOCP engine + isolated TaskExecutor** — `CreateIoCompletionPort`,
  `AcceptEx`, `WSARecv`, and `WSASend` handle network I/O on IOCP completion
  workers, while a bounded `TaskExecutor` pool executes application request
  handlers off the I/O threads with strict per-connection FIFO response ordering
  and `503 Service Unavailable` backpressure when saturated.
- **HTTP/1.1 subset** — `GET`, `HEAD` (transparently falls back to `GET`), and
  `POST`, with persistent keep-alive connections, request pipelining,
  `Content-Length` requests/responses, chunked transfer-encoded **request**
  parsing, and an optional bounded `ChunkedResponseWriter` API for incremental
  chunked response streaming (standard routes continue to use `Content-Length`).
- **Incremental, hostile-input-safe parsing** — fragmented TCP streams are parsed
  byte-by-byte as they arrive; malformed, ambiguous framing, or oversized requests
  are rejected, never buffered unboundedly (8 KiB request line · 16 KiB headers ·
  100 header fields · 1 MiB body · 64 KiB chunked metadata · 2 MiB queued output
  per connection).
- **Timeouts & connection caps** — configurable monotonic-clock idle keep-alive
  (30 s), header (10 s), and body (30 s) timeouts plus a `max_connections` limit
  (4,096 default) and per-connection pending-request cap (64 default).
- **Graceful shutdown & cooperative cancellation** — `TaskExecutor` supports
  C++20 `std::stop_token` cooperative cancellation with a configurable
  `shutdown_grace_ms` grace period (5 s default). On `CTRL_C_EVENT` /
  `CTRL_BREAK_EVENT` / `CTRL_CLOSE_EVENT`, the listener closes, the timeout
  reaper stops, active sockets cancel pending I/O via `CancelIoEx` and close,
  `TaskExecutor` signals cancellation and joins workers safely (never detaching),
  IOCP completions drain, and all worker threads join.
- **Live operations console** — single-process static serving of the dashboard,
  polling the backend every second (1s/2s/5s selectable): derived
  requests/s · bytes/s · errors/s charts with hover inspection, real process
  CPU / working-set / thread / handle meters, IOCP I/O counters, `TaskExecutor`
  queue/worker telemetry, handler latency percentiles (p50/p95/p99), socket
  bytes received vs sent, timeout disconnects, a live event feed (last 120
  requests), per-route and per-status breakdowns, a route tester, a one-click
  traffic generator, a browser-originated load benchmark, and a `Ctrl+K` command
  palette.
- **Tested** — eight CTest suites (`http_parser`, `byte_buffer`, `io_context`,
  `task_executor`, `http_parser_fuzz`, `server_integration`,
  `concurrency_stress`, and `response_streaming`) plus Python load and
  multi-scenario benchmark scripts (`tests/load_http_server.py`,
  `tests/benchmark_suite.py`).
- **Zero backend dependencies** — nothing to vendor or install beyond the Windows
  SDK (`ws2_32`, `mswsock`, `psapi`).

## Quick start

### Requirements

| | |
|---|---|
| **OS** | Windows 10 or later (WinSock2 `ws2_32` + `mswsock`) |
| **Build** | CMake 3.20+ |
| **Compiler** | C++20 — Visual Studio 2022 (MSVC) or MinGW-w64 (GCC) |
| **Node.js** | 20+ — only to build the React frontend into `web/` |

### Easiest: `run.bat`

Double-click [`run.bat`](run.bat) (or `.\run.bat` in PowerShell). It builds
`build\http_server.exe` if needed, opens <http://localhost:8080>, and starts the
server. *Tip:* build the frontend first (step 1 below) so the console is included.

### Manual build

```powershell
# 1. Build the frontend (source in frontend/, output generated into web/)
npm --prefix frontend install
npm --prefix frontend run build

# 2a. MSVC (Visual Studio 2022)
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\http_server.exe

# 2b. …or MinGW-w64 (GCC)
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
.\build\http_server.exe
```

By default the server binds loopback (`127.0.0.1`) on port **8080** — open
<http://127.0.0.1:8080> in your browser, or pass a custom port (`1`–`65535`):

```powershell
.\build\http_server.exe 9090
```

> The backend runs fine without `web/` (API-only): if the frontend has not been
> built yet, startup still succeeds and only the console assets are absent.
> `web/` is generated output — never edit it directly; change `frontend/` instead.

## Architecture

```mermaid
flowchart LR
    client["Client<br/>(browser / curl)"]

    subgraph server["http_server.exe — single process"]
        iocp["IoContext<br/>IOCP completion port"]
        conn["Connection<br/>overlapped accept/recv/send + FIFO ordering"]
        parser["HttpParser<br/>incremental, bounded"]
        exec["TaskExecutor<br/>bounded app worker pool"]
        router["Router<br/>exact-match dispatch"]
        reaper["Timeout reaper<br/>idle / header / body deadlines"]
        assets["Static web assets<br/>web/ preloaded at startup"]
        metrics["Metrics + event ring<br/>(last 120 requests, 512 latency samples)"]
    end

    client -->|"AcceptEx / WSARecv"| iocp
    iocp --> conn
    conn --> parser
    parser -->|"try_submit (503 if full)"| exec
    exec --> router
    reaper -.->|"monotonic deadlines"| conn
    router -->|"responses + JSON APIs"| conn
    conn -->|"WSASend"| client
    assets -.->|"GET /, /app.js, /app.css"| router
    router -.-> metrics
    metrics -.->|"GET /api/status · /api/events"| router
```

1. **Listener & accept** — accepted sockets are associated with a single IOCP
   completion port (`IoContext`).
2. **Per-operation overlapped contexts** — accept, receive, and send each keep a
   dedicated overlapped context alive until completion, so connection and buffer
   storage outlive the asynchronous operation.
3. **Incremental parsing** — `HttpParser` consumes arbitrarily fragmented and
   pipelined TCP streams deterministically, enforcing the size/count limits
   above and rejecting malformed requests.
4. **Routing** — `Router` does exact-match dispatch for `GET` / `HEAD` / `POST`
   (path only, query string ignored), returning `404` for unmatched paths and
   `501` for unsupported methods.
5. **Static serving** — on startup the executable preloads `web/` assets from
   the directory adjacent to the binary (copied there by CMake post-build) and
   serves them from memory.

### Project structure

```text
.
├── .github/workflows/       # CI (Windows build + tests) and GitHub Pages deploy
├── include/http_server/     # Public headers: IoContext, Connection, HttpParser,
│                            #   Router, Server, ByteBuffer, SocketOps
├── src/                     # C++20 IOCP server implementation + main.cpp entrypoint
├── tests/                   # CTest suites + Python load-testing tool
│   ├── test_buffer.cpp
│   ├── test_http_parser.cpp
│   ├── test_io_context.cpp
│   ├── test_server.cpp
│   ├── load_http_server.py
│   └── LOAD_TESTING.md
├── frontend/                # React + Vite + Framer Motion SOURCE (edit here)
│   ├── src/                 #   components, hooks, styles
│   ├── index.html           #   Vite entry
│   └── vite.config.js       #   emits ../web/{index.html,app.js,app.css}
├── web/                     # GENERATED bundle (do not edit; gitignored)
├── CMakeLists.txt           # CMake 3.20+ build & CTest configuration
└── run.bat                  # One-click build-and-run for Windows
```

## API endpoints

| Method | Path | Response | Description |
|---|---|---|---|
| `GET` | `/` | `200 text/html` | Interactive operations console |
| `GET` | `/app.css` | `200 text/css` | Console stylesheet |
| `GET` | `/app.js` | `200 text/javascript` | Console client & demo simulation engine |
| `GET` | `/favicon.svg` | `200 image/svg+xml` | Console icon |
| `GET` | `/health` | `200 application/json` | Health check — `{"status":"ok"}` |
| `GET` | `/api/status` | `200 application/json` | Live connections, server info, Win32 process metrics & request telemetry |
| `GET` | `/api/events` | `200 application/json` | Newest-first ring buffer of the last 120 handled requests |
| `POST` | `/echo` | `200 application/octet-stream` | Echoes the request body (max 1 MiB) |

<details>
<summary><code>/api/status</code> response shape</summary>

`server` (pid, bind address, port, worker count, uptime, start time),
`process` (cumulative CPU time, working set, private bytes, handle and thread
counts — read via Win32 on every call), and `metrics`: `metrics.requests`,
`metrics.errorResponses`, `metrics.requestBodyBytes`,
`metrics.responseBytesGenerated`, `metrics.requestsByRoute`, and
`metrics.responsesByStatus`. Counts are process-lifetime totals. Response
bytes are the serialized response size produced by the handler, not
confirmation the client received every byte. Route keys omit query strings
and are bounded together; excess distinct routes are grouped under `<other>`.

</details>
<details>
<summary><code>/api/events</code> response shape</summary>

`{seq, timestampMs, method, target, status, requestBodyBytes, responseBytes}`
per event, newest first. Every handled request is recorded — including the
console's own polls, which the UI hides behind a “Hide polls” toggle. The
ring is in-memory only and resets on restart.

</details>

Unmatched paths return `404`; unsupported methods return `501`.

Try it:

```powershell
curl.exe -i http://127.0.0.1:8080/health
curl.exe -i http://127.0.0.1:8080/api/status
curl.exe -X POST --data-binary "hello IOCP" http://127.0.0.1:8080/echo
```

## Load testing

An optional Python load/stress client lives in
[`tests/load_http_server.py`](tests/load_http_server.py) — see
[`tests/LOAD_TESTING.md`](tests/LOAD_TESTING.md) for usage and benchmarking.
You can also fire the in-console traffic generator / browser load benchmark.

## Known limitations

- **Windows only** — IOCP is the point of the project; Linux/epoll is a
  possible post-v1 stretch goal.
- **No TLS** and **no HTTP/2** — plain HTTP/1.1 on loopback by default.
  Treat it as local tooling / a learning reference, not a production edge
  server (see [SECURITY.md](SECURITY.md)).

## Contributing

Bug reports, fixes, and features are welcome — see
[CONTRIBUTING.md](CONTRIBUTING.md) for setup and ground rules, and
[CHANGELOG.md](CHANGELOG.md) for what's changed. Security issues should be
reported privately per [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE) © 2026 Sarjesh Nistane.
