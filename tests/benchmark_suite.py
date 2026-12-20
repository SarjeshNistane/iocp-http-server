#!/usr/bin/env python3
"""Multi-scenario HTTP/1.1 benchmark suite for the IOCP HTTP Server.

Supports both localhost and remote client/server runs, warm-up phases, repeated
runs, latency percentiles (min/avg/p50/p90/p95/p99/max), throughput, error
breakdown, environment metadata capture, and JSON/CSV/Markdown reporting.

Never fabricates numbers: every reported metric is measured directly from live
HTTP socket traffic against the configured target host and port.
"""

from __future__ import annotations

import argparse
import asyncio
import csv
from dataclasses import asdict, dataclass, field
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import platform
import random
import socket
import sys
import time
from typing import Any


SCENARIOS: dict[str, dict[str, Any]] = {
    "baseline": {"method": "GET", "path": "/health", "connections": 1, "keep_alive": True, "payload_bytes": 0, "description": "Single-client keep-alive baseline"},
    "low": {"method": "GET", "path": "/health", "connections": 4, "keep_alive": True, "payload_bytes": 0, "description": "Low-concurrency keep-alive (4 clients)"},
    "medium": {"method": "GET", "path": "/health", "connections": 16, "keep_alive": True, "payload_bytes": 0, "description": "Medium-concurrency keep-alive (16 clients)"},
    "high": {"method": "GET", "path": "/health", "connections": 64, "keep_alive": True, "payload_bytes": 0, "description": "High-concurrency keep-alive (64 clients)"},
    "churn": {"method": "GET", "path": "/health", "connections": 16, "keep_alive": False, "payload_bytes": 0, "description": "Connection-churn workload (Connection: close per request)"},
    "post-small": {"method": "POST", "path": "/echo", "connections": 16, "keep_alive": True, "payload_bytes": 128, "description": "Concurrent POST /echo (128 B body)"},
    "post-large": {"method": "POST", "path": "/echo", "connections": 8, "keep_alive": True, "payload_bytes": 16384, "description": "Concurrent POST /echo (16 KiB body)"},
    "chunked-post": {"method": "POST", "path": "/echo", "connections": 8, "keep_alive": True, "payload_bytes": 1024, "chunked": True, "description": "Concurrent chunked POST /echo (1 KiB body)"},
}


@dataclass
class ScenarioResult:
    scenario: str
    description: str
    run_index: int
    duration_s: float
    connections: int
    keep_alive: bool
    payload_bytes: int
    total_requests: int = 0
    succeeded: int = 0
    failed: int = 0
    connect_failures: int = 0
    timeouts: int = 0
    http_errors: int = 0
    bytes_received: int = 0
    rps: float = 0.0
    throughput_bytes_per_s: float = 0.0
    min_ms: float | None = None
    avg_ms: float | None = None
    p50_ms: float | None = None
    p90_ms: float | None = None
    p95_ms: float | None = None
    p99_ms: float | None = None
    p999_ms: float | None = None
    max_ms: float | None = None
    status_counts: dict[str, int] = field(default_factory=dict)
    error_examples: list[str] = field(default_factory=list)


def percentile(ordered: list[float], p: float) -> float | None:
    if not ordered:
        return None
    idx = max(0, min(len(ordered) - 1, math.ceil(p * len(ordered)) - 1))
    return round(ordered[idx], 4)


def build_request(
    host_header: str,
    method: str,
    path: str,
    keep_alive: bool,
    payload: bytes,
    chunked: bool = False,
) -> bytes:
    conn = "keep-alive" if keep_alive else "close"
    lines = [
        f"{method} {path} HTTP/1.1",
        f"Host: {host_header}",
        f"Connection: {conn}",
    ]
    if method == "POST":
        lines.append("Content-Type: application/octet-stream")
        if chunked:
            lines.append("Transfer-Encoding: chunked")
            body = f"{len(payload):x}\r\n".encode("ascii") + payload + b"\r\n0\r\n\r\n"
            return ("\r\n".join(lines) + "\r\n\r\n").encode("ascii") + body
        lines.append(f"Content-Length: {len(payload)}")
    head = ("\r\n".join(lines) + "\r\n\r\n").encode("ascii")
    return head + payload if method == "POST" else head


async def read_http_response(
    reader: asyncio.StreamReader,
    timeout_s: float,
) -> tuple[int, int, bool]:
    status_line = await asyncio.wait_for(reader.readline(), timeout=timeout_s)
    if not status_line.endswith(b"\r\n"):
        raise ValueError(f"incomplete status line: {status_line[:80]!r}")
    parts = status_line[:-2].split(b" ", 2)
    if len(parts) < 2 or not parts[0].startswith(b"HTTP/1."):
        raise ValueError(f"malformed status line: {status_line[:80]!r}")
    status = int(parts[1])
    total_bytes = len(status_line)
    content_length = 0
    server_close = False

    while True:
        line = await asyncio.wait_for(reader.readline(), timeout=timeout_s)
        total_bytes += len(line)
        if not line.endswith(b"\r\n"):
            raise ValueError("incomplete header line")
        if line == b"\r\n":
            break
        name, sep, val = line[:-2].partition(b":")
        if not sep:
            raise ValueError("malformed header")
        key = name.strip().lower()
        value = val.strip().lower()
        if key == b"content-length":
            content_length = int(value)
        elif key == b"connection" and value == b"close":
            server_close = True

    if content_length > 0:
        body = await asyncio.wait_for(reader.readexactly(content_length), timeout=timeout_s)
        total_bytes += len(body)
    return status, total_bytes, server_close


async def run_scenario_once(
    host: str,
    port: int,
    name: str,
    cfg: dict[str, Any],
    duration_s: float,
    warmup_s: float,
    timeout_s: float,
    run_index: int,
    max_samples: int,
) -> ScenarioResult:
    connections = int(cfg["connections"])
    keep_alive = bool(cfg["keep_alive"])
    method = str(cfg["method"])
    path = str(cfg["path"])
    payload_bytes = int(cfg["payload_bytes"])
    chunked = bool(cfg.get("chunked", False))
    payload = (b"x" * payload_bytes) if payload_bytes > 0 else b""
    host_header = f"{host}:{port}" if port not in (80, 443) else host
    req_bytes = build_request(host_header, method, path, keep_alive, payload, chunked=chunked)

    res = ScenarioResult(
        scenario=name,
        description=str(cfg["description"]),
        run_index=run_index,
        duration_s=duration_s,
        connections=connections,
        keep_alive=keep_alive,
        payload_bytes=payload_bytes,
    )

    samples: list[float] = []
    rng = random.Random(0xBEEF + run_index)
    t_start = time.perf_counter()
    measure_start = t_start + warmup_s
    measure_end = measure_start + duration_s

    async def worker() -> None:
        reader: asyncio.StreamReader | None = None
        writer: asyncio.StreamWriter | None = None
        try:
            while time.perf_counter() < measure_end:
                if writer is None or reader is None:
                    try:
                        reader, writer = await asyncio.wait_for(
                            asyncio.open_connection(host, port),
                            timeout=timeout_s,
                        )
                    except (OSError, asyncio.TimeoutError) as err:
                        if time.perf_counter() >= measure_start:
                            res.connect_failures += 1
                            res.failed += 1
                            if len(res.error_examples) < 5:
                                res.error_examples.append(f"connect: {type(err).__name__}: {err}")
                        await asyncio.sleep(0.01)
                        continue

                op_start = time.perf_counter()
                try:
                    writer.write(req_bytes)
                    await asyncio.wait_for(writer.drain(), timeout=timeout_s)
                    status, nbytes, server_close = await read_http_response(reader, timeout_s)
                    op_end = time.perf_counter()
                except asyncio.TimeoutError:
                    if measure_start <= op_start < measure_end:
                        res.timeouts += 1
                        res.failed += 1
                    writer.close()
                    reader = writer = None
                    continue
                except (OSError, ValueError, asyncio.IncompleteReadError) as err:
                    if measure_start <= op_start < measure_end:
                        res.failed += 1
                        if len(res.error_examples) < 5:
                            res.error_examples.append(f"{type(err).__name__}: {err}")
                    writer.close()
                    reader = writer = None
                    continue

                if measure_start <= op_start and op_end <= measure_end:
                    latency_ms = (op_end - op_start) * 1000.0
                    res.total_requests += 1
                    res.bytes_received += nbytes
                    s_key = str(status)
                    res.status_counts[s_key] = res.status_counts.get(s_key, 0) + 1
                    if 200 <= status < 400:
                        res.succeeded += 1
                    else:
                        res.http_errors += 1
                        res.failed += 1
                    if len(samples) < max_samples:
                        samples.append(latency_ms)
                    else:
                        idx = rng.randrange(res.total_requests)
                        if idx < max_samples:
                            samples[idx] = latency_ms

                if not keep_alive or server_close:
                    writer.close()
                    try:
                        await writer.wait_closed()
                    except OSError:
                        pass
                    reader = writer = None
        finally:
            if writer is not None:
                writer.close()
                try:
                    await writer.wait_closed()
                except OSError:
                    pass

    await asyncio.gather(*(worker() for _ in range(connections)))

    if duration_s > 0:
        res.rps = round(res.succeeded / duration_s, 2)
        res.throughput_bytes_per_s = round(res.bytes_received / duration_s, 2)
    if samples:
        ordered = sorted(samples)
        res.min_ms = round(ordered[0], 4)
        res.max_ms = round(ordered[-1], 4)
        res.avg_ms = round(sum(ordered) / len(ordered), 4)
        res.p50_ms = percentile(ordered, 0.50)
        res.p90_ms = percentile(ordered, 0.90)
        res.p95_ms = percentile(ordered, 0.95)
        res.p99_ms = percentile(ordered, 0.99)
        res.p999_ms = percentile(ordered, 0.999)
    return res


def fetch_server_status(host: str, port: int, timeout_s: float = 2.0) -> dict[str, Any] | None:
    try:
        with socket.create_connection((host, port), timeout=timeout_s) as sock:
            sock.settimeout(timeout_s)
            req = f"GET /api/status HTTP/1.1\r\nHost: {host}:{port}\r\nConnection: close\r\n\r\n".encode("ascii")
            sock.sendall(req)
            chunks: list[bytes] = []
            while True:
                data = sock.recv(4096)
                if not data:
                    break
                chunks.append(data)
        raw = b"".join(chunks)
        _, sep, body = raw.partition(b"\r\n\r\n")
        if not sep:
            return None
        return json.loads(body.decode("utf-8"))
    except (OSError, ValueError, json.JSONDecodeError):
        return None


def collect_environment(host: str, port: int) -> dict[str, Any]:
    is_loopback = host in ("127.0.0.1", "::1", "localhost")
    return {
        "timestamp_utc": datetime.now(timezone.utc).isoformat(),
        "os": platform.platform(),
        "machine": platform.machine(),
        "processor": platform.processor(),
        "logical_cpus": os.cpu_count(),
        "python_version": platform.python_version(),
        "target_host": host,
        "target_port": port,
        "network_mode": "localhost-loopback" if is_loopback else "external-network",
    }


def render_markdown(report: dict[str, Any]) -> str:
    env = report["environment"]
    lines = [
        "# IOCP HTTP/1.1 Server — Benchmark Report",
        "",
        "## Environment",
        "",
        f"- **Timestamp (UTC):** {env['timestamp_utc']}",
        f"- **OS:** {env['os']}",
        f"- **CPU / Logical Cores:** {env['processor'] or env['machine']} ({env['logical_cpus']} logical)",
        f"- **Python:** {env['python_version']}",
        f"- **Target:** `{env['target_host']}:{env['target_port']}` ({env['network_mode']})",
        "",
        "## Results",
        "",
        "| Scenario | Conns | Keep-Alive | Payload | RPS | Avg ms | p50 ms | p95 ms | p99 ms | p999 ms | Errors |",
        "|---|---:|:---:|---:|---:|---:|---:|---:|---:|---:|---:|",
    ]
    for r in report["results"]:
        lines.append(
            f"| {r['scenario']} | {r['connections']} | {'yes' if r['keep_alive'] else 'no'} "
            f"| {r['payload_bytes']} B | {r['rps']:.1f} | {r['avg_ms'] or 0:.2f} "
            f"| {r['p50_ms'] or 0:.2f} | {r['p95_ms'] or 0:.2f} | {r['p99_ms'] or 0:.2f} "
            f"| {r['p999_ms'] or 0:.2f} | {r['failed']} |"
        )
    before = report.get("server_status_before")
    after = report.get("server_status_after")
    if isinstance(before, dict) and isinstance(after, dict):
        bp = before.get("process") or {}
        ap = after.get("process") or {}
        cpu_delta = ap.get("cpuTimeMs", 0) - bp.get("cpuTimeMs", 0)
        ws_mb = ap.get("workingSetBytes", 0) / (1024 * 1024)
        peak_mb = ap.get("peakWorkingSetBytes", 0) / (1024 * 1024)
        lines.extend([
            "",
            "## Server Process Resource Snapshot (`/api/status`)",
            "",
            f"- **CPU time consumed during benchmark:** {cpu_delta} ms",
            f"- **Working set after benchmark:** {ws_mb:.2f} MiB (peak: {peak_mb:.2f} MiB)",
            f"- **Threads / Handles:** {ap.get('threadCount', 'n/a')} / {ap.get('handleCount', 'n/a')}",
        ])
    lines.extend([
        "",
        "## Notes",
        "",
        "- Client-observed throughput and latencies are measured over real TCP sockets.",
        "- Loopback measurements exclude physical network latency and switch overhead.",
        "- No synthetic or fabricated benchmark numbers are included.",
        "",
    ])
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Multi-scenario HTTP/1.1 benchmark suite")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument(
        "--scenarios",
        default="baseline,low,medium,churn,post-small",
        help=f"Comma-separated list of scenarios ({', '.join(SCENARIOS)})",
    )
    parser.add_argument("--duration", type=float, default=3.0, help="Measurement duration per run (seconds)")
    parser.add_argument("--warmup", type=float, default=0.5, help="Warm-up duration per run (seconds)")
    parser.add_argument("--runs", type=int, default=1, help="Repetitions per scenario")
    parser.add_argument("--timeout", type=float, default=5.0, help="Per-request/connect timeout (seconds)")
    parser.add_argument("--max-samples", type=int, default=20000)
    parser.add_argument("--json", type=Path, help="Write JSON report path")
    parser.add_argument("--csv", type=Path, help="Write CSV report path")
    parser.add_argument("--markdown", type=Path, help="Write Markdown report path")
    args = parser.parse_args()

    selected = [s.strip() for s in args.scenarios.split(",") if s.strip()]
    unknown = [s for s in selected if s not in SCENARIOS]
    if unknown:
        print(f"Unknown scenarios: {', '.join(unknown)}", file=sys.stderr)
        return 2

    env = collect_environment(args.host, args.port)
    status_before = fetch_server_status(args.host, args.port)
    results: list[dict[str, Any]] = []

    for name in selected:
        cfg = SCENARIOS[name]
        for run_idx in range(1, args.runs + 1):
            print(f"Running scenario '{name}' (run {run_idx}/{args.runs}, {cfg['connections']} conns, {args.duration}s)...")
            result = asyncio.run(
                run_scenario_once(
                    args.host,
                    args.port,
                    name,
                    cfg,
                    args.duration,
                    args.warmup,
                    args.timeout,
                    run_idx,
                    args.max_samples,
                )
            )
            results.append(asdict(result))
            print(
                f"  -> {result.succeeded} ok, {result.failed} err, "
                f"{result.rps:.1f} rps, p50={result.p50_ms}ms, p95={result.p95_ms}ms, "
                f"p99={result.p99_ms}ms, p999={result.p999_ms}ms"
            )

    status_after = fetch_server_status(args.host, args.port)
    report: dict[str, Any] = {
        "environment": env,
        "server_status_before": status_before,
        "server_status_after": status_after,
        "results": results,
    }

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2), encoding="utf-8")
    if args.csv and results:
        args.csv.parent.mkdir(parents=True, exist_ok=True)
        fieldnames = [k for k in results[0].keys() if k not in ("status_counts", "error_examples")]
        with args.csv.open("w", newline="", encoding="utf-8") as fh:
            writer = csv.DictWriter(fh, fieldnames=fieldnames)
            writer.writeheader()
            for row in results:
                writer.writerow({k: row[k] for k in fieldnames})
    if args.markdown:
        args.markdown.parent.mkdir(parents=True, exist_ok=True)
        args.markdown.write_text(render_markdown(report), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
