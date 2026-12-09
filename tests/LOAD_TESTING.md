# HTTP keep-alive load test

`load_http_server.py` is a dependency-free Python 3.10+ client for the standalone
server's `GET /health` route. It opens each profile's keep-alive connections
before the warm-up interval, issues sequential HTTP/1.1 requests on each
connection, verifies every status and response body, then reports throughput
and p50/p99/p999 request latency.

Start the server in one terminal:

```powershell
.\build\http_server.exe 8080
```

In another terminal, run the default 256, 1,000, and 2,500 connection profile:

```powershell
python .\tests\load_http_server.py `
  --host 127.0.0.1 `
  --port 8080 `
  --connections 256 1000 2500 `
  --warmup-seconds 5 `
  --duration-seconds 30 `
  --placement same-machine `
  --server-build "compiler/version; CMake configuration; build flags" `
  --json-out .\build\load-results.json
```

The command exits nonzero if a measured request fails or has an unexpected
response. Latency percentiles are computed from a seeded reservoir sample capped at
200,000 observations by default; request totals and throughput remain exact.
JSON output includes the sample count and client machine/runtime
metadata. Supply the actual server compiler/build settings rather than relying
on the example.

## Connection churn and slow readers

The two stress profiles are opt-in and run after the keep-alive tiers. Churn
opens a new connection per health request, requires the server to close it, and
reports connect-to-close latency:

```powershell
python .\tests\load_http_server.py `
  --connections 256 `
  --churn-requests 10000 `
  --churn-concurrency 32 `
  --warmup-seconds 5 `
  --duration-seconds 30 `
  --json-out .\build\load-stress-results.json
```

The slow-reader profile sends a bounded POST body to `/echo`, then deliberately
reads the echoed body in small delayed chunks. At the same time it keeps fast
`/health` clients active, verifying that slow response consumers do not break
independent connections:

```powershell
python .\tests\load_http_server.py `
  --connections 256 `
  --slow-reader-count 4 `
  --slow-reader-fast-connections 16 `
  --slow-reader-body-bytes 262144 `
  --slow-reader-receive-buffer-bytes 8192 `
  --slow-reader-chunk-bytes 512 `
  --slow-reader-delay-ms 2 `
  --warmup-seconds 5 `
  --duration-seconds 30 `
  --json-out .\build\load-stress-results.json
```

The stress options can be combined in one run. Churn defaults to 32 concurrent
attempts; slow readers and churn are disabled unless their counts are supplied.
The slow-reader body is capped below the server's 1 MiB queued-response limit
to leave room for HTTP response headers. The client also constrains its receive
buffer and inserts a delay between body chunks to exercise TCP backpressure. A
slow-reader run reports fast-client throughput/latency plus slow-reader
completion, latency, and error counts. These profiles are correctness/stress
checks, not substitutes for OS-level handle, CPU, and working-set measurements.

For an initial smoke run, lower the profile size and duration:

```powershell
python .\tests\load_http_server.py --connections 8 --warmup-seconds 1 --duration-seconds 2
```

The harness measures keep-alive concurrency, throughput, latency, churn, and a
mixed slow-reader/fast-client profile. It does not test chunked-body throughput,
CPU utilization, or working-set growth. Record CPU and memory externally during
longer runs, and do not treat a loopback result as a same-LAN measurement.

## Recorded local run

Run on 2026-12-07 against the Release server, bound to loopback:

- Windows 11 Home Single Language, build 26300
- Intel Core i5-11400H, 6 cores / 12 logical processors; 15.7 GiB RAM
- MSYS2 UCRT64 GCC 16.2.0; CMake 4.4.4; MinGW Makefiles
- C++20 Release build: `-O3 -DNDEBUG -std=c++20`; Python 3.10.11 client
- Same-machine client/server; `/health`; 5 s warm-up and 30 s per sustained tier
- Seed 1; latency percentiles use a 200,000-observation reservoir sample

Reproduce the combined keep-alive, churn, and slow-reader run (start the server
first as shown above):

```powershell
python .\tests\load_http_server.py `
  --host 127.0.0.1 `
  --port 8080 `
  --connections 256 1000 2500 `
  --warmup-seconds 5 `
  --duration-seconds 30 `
  --churn-requests 10000 `
  --churn-concurrency 32 `
  --slow-reader-count 4 `
  --slow-reader-fast-connections 16 `
  --slow-reader-body-bytes 262144 `
  --slow-reader-receive-buffer-bytes 8192 `
  --slow-reader-chunk-bytes 512 `
  --slow-reader-delay-ms 2 `
  --placement same-machine `
  --server-build "MSYS2 UCRT64 GCC 16.2.0; CMake MinGW Makefiles; Release; C++20" `
  --json-out .\build\load-results.json
```

| Profile | Connections | Completed | Requests/s | p50 ms | p99 ms | p999 ms | Errors |
|---|---:|---:|---:|---:|---:|---:|---:|
| Keep-alive | 256 | 406,191 | 13,539.7 | 18.560 | 24.518 | 38.061 | 0 |
| Keep-alive | 1,000 | 351,147 | 11,704.9 | 83.343 | 101.281 | 120.918 | 0 |
| Keep-alive | 2,500 | 305,109 | 10,170.3 | 249.450 | 288.288 | 296.004 | 0 |
| Connection churn | 32 max concurrent; 10,000 attempts | 10,000 | 3,224.2 | 8.860 | 11.927 | 12.317 | 0 |
| Slow readers + fast health clients | 4 slow + 16 fast | 394,304 | 13,143.5 | 1.197 | 1.788 | 2.284 | 0 |

All 2,500 keep-alive connections were established. Four slow readers each
received the full 256 KiB echo body; their mean completion time was 7.96 s while
the 16 fast health clients continued without errors.

The churn profile initially exposed intermittent resets before response headers
(7-9 failures per 10,000 attempts). A fast send completion could race with the
later close-after-send flag update and re-arm a receive on a connection that was
already meant to close. The response queue now records that close intent before
submitting the send. After the fix, the isolated 10,000-request churn retest and
the complete combined profile both completed with zero errors. The load client
also reports the phase of a failed churn request to make future failures easier
to diagnose.

In a separate 2,500-connection run, one-second process samples showed server CPU
averaging 2.0% (peak 2.6% of the machine's 12 logical processors), working set
peaking at 62.3 MiB, private memory at 58.7 MiB, and handles at 7,668. About
three seconds after clients closed, the process returned to 168 handles, 7.8 MiB
working set, and 3.3 MiB private memory. These are point-in-time process samples,
not a long-duration leak or system-wide CPU test.

These are local loopback results on one machine, so the load generator shares
the server's CPU and the figures are not a same-LAN or cross-machine benchmark.
Latency increases substantially at 1,000-2,500 connections; treat the numbers
as a reproducible baseline, not a performance guarantee or a high-throughput
claim. The Release build's four CTest tests also passed before the run.
