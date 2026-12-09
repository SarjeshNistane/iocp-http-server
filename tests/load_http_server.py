#!/usr/bin/env python3
"""Repeatable HTTP/1.1 keep-alive load test for the local demo server."""

from __future__ import annotations

import argparse
import asyncio
from datetime import datetime, timezone
import json
import math
import os
import platform
import random
import socket
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


TOOL_VERSION = "1.1"
MAX_RESPONSE_BODY_BYTES = 1024 * 1024
REQUEST = (
    b"GET /health HTTP/1.1\r\n"
    b"Host: localhost\r\n"
    b"Connection: keep-alive\r\n"
    b"\r\n"
)
EXPECTED_BODY = b'{"status":"ok"}\n'
MAX_HEADER_BYTES = 16 * 1024


@dataclass
class RunStats:
    completed: int = 0
    errors: int = 0
    warmup_errors: int = 0
    connections_established: int = 0
    total_latency_ms: float = 0.0
    samples_ms: list[float] = field(default_factory=list)
    error_examples: list[str] = field(default_factory=list)


def record_success(
    stats: RunStats,
    started: float,
    completed: float,
    sample_capacity: int,
    rng: random.Random,
) -> None:
    latency_ms = (completed - started) * 1000.0
    stats.completed += 1
    stats.total_latency_ms += latency_ms
    if len(stats.samples_ms) < sample_capacity:
        stats.samples_ms.append(latency_ms)
    else:
        replacement = rng.randrange(stats.completed)
        if replacement < sample_capacity:
            stats.samples_ms[replacement] = latency_ms


async def read_response(
    reader: asyncio.StreamReader,
    request_timeout: float,
) -> tuple[int, dict[bytes, bytes]]:
    async def read_headers() -> tuple[int, dict[bytes, bytes]]:
        status_line = await reader.readline()
        if not status_line.endswith(b"\r\n"):
            raise ValueError(f"invalid or incomplete HTTP status line: {status_line[:120]!r}")
        status_parts = status_line[:-2].split(b" ", 2)
        if len(status_parts) != 3 or status_parts[0] != b"HTTP/1.1":
            raise ValueError(f"unexpected status line: {status_line[:120]!r}")
        try:
            status = int(status_parts[1])
        except ValueError as error:
            raise ValueError(f"invalid HTTP status code: {status_parts[1]!r}") from error

        headers: dict[bytes, bytes] = {}
        header_bytes = len(status_line)
        while True:
            line = await reader.readline()
            header_bytes += len(line)
            if header_bytes > MAX_HEADER_BYTES:
                raise ValueError("response headers exceeded 16 KiB")
            if not line.endswith(b"\r\n"):
                raise ValueError("invalid or incomplete HTTP response header")
            if line == b"\r\n":
                break
            name, separator, value = line[:-2].partition(b":")
            if not separator:
                raise ValueError(f"malformed response header: {line[:120]!r}")
            normalized_name = name.strip().lower()
            if normalized_name in headers:
                raise ValueError(f"duplicate response header: {normalized_name!r}")
            headers[normalized_name] = value.strip()

        return status, headers

    return await asyncio.wait_for(read_headers(), timeout=request_timeout)


async def read_response_body(
    reader: asyncio.StreamReader,
    headers: dict[bytes, bytes],
    request_timeout: float,
    expected_body: bytes,
    expect_close: bool,
    slow_chunk_bytes: int = 0,
    slow_delay_seconds: float = 0.0,
) -> int:
    content_length = headers.get(b"content-length")
    if content_length is None:
        raise ValueError("response is missing Content-Length")
    try:
        body_length = int(content_length)
    except ValueError as error:
        raise ValueError("response has an invalid Content-Length") from error
    if body_length < 0 or body_length > MAX_RESPONSE_BODY_BYTES:
        raise ValueError(f"unexpected response body length: {body_length}")
    if body_length != len(expected_body):
        raise ValueError(
            f"response body length mismatch: expected {len(expected_body)}, got {body_length}"
        )

    connection = headers.get(b"connection", b"").lower()
    if expect_close and connection != b"close":
        raise ValueError(f"expected Connection: close, got {connection!r}")
    if not expect_close and connection == b"close":
        raise ValueError("server closed a connection requested as keep-alive")

    sleep_count = 0
    if slow_chunk_bytes <= 0:
        body = await asyncio.wait_for(
            reader.readexactly(body_length),
            timeout=request_timeout,
        )
        if body != expected_body:
            raise ValueError(f"unexpected response body: {body[:120]!r}")
    else:
        offset = 0
        while offset < body_length:
            end = min(offset + slow_chunk_bytes, body_length)
            chunk = await asyncio.wait_for(
                reader.readexactly(end - offset),
                timeout=request_timeout,
            )
            if chunk != expected_body[offset:end]:
                raise ValueError(f"unexpected response body near byte {offset}")
            offset = end
            if offset < body_length and slow_delay_seconds:
                await asyncio.get_running_loop().run_in_executor(
                    None,
                    time.sleep,
                    slow_delay_seconds,
                )
                sleep_count += 1

    if expect_close:
        trailing = await asyncio.wait_for(reader.read(1), timeout=request_timeout)
        if trailing:
            raise ValueError("server sent bytes beyond the declared response body")
    return sleep_count


async def read_health_response(
    reader: asyncio.StreamReader,
    request_timeout: float,
) -> None:
    status, headers = await read_response(reader, request_timeout)
    if status != 200:
        raise ValueError(f"health endpoint returned status {status}")
    await read_response_body(
        reader,
        headers,
        request_timeout,
        EXPECTED_BODY,
        expect_close=False,
    )


async def run_worker(
    reader: asyncio.StreamReader,
    writer: asyncio.StreamWriter,
    stats: RunStats,
    measurement_start: float,
    measurement_end: float,
    request_timeout: float,
    sample_capacity: int,
    rng: random.Random,
) -> None:
    try:
        while time.perf_counter() < measurement_end:
            started = time.perf_counter()
            try:
                writer.write(REQUEST)
                await asyncio.wait_for(writer.drain(), timeout=request_timeout)
                await read_health_response(reader, request_timeout)
            except (asyncio.TimeoutError, OSError, ValueError, asyncio.IncompleteReadError) as error:
                if measurement_start <= started < measurement_end:
                    stats.errors += 1
                else:
                    stats.warmup_errors += 1
                if len(stats.error_examples) < 5:
                    stats.error_examples.append(f"{type(error).__name__}: {error}")
                return

            completed = time.perf_counter()
            if measurement_start <= started and completed <= measurement_end:
                record_success(stats, started, completed, sample_capacity, rng)
    finally:
        writer.close()
        try:
            await writer.wait_closed()
        except OSError:
            pass


def percentile(samples: list[float], value: float) -> float | None:
    if not samples:
        return None
    ordered = sorted(samples)
    index = max(0, math.ceil(value * len(ordered)) - 1)
    return ordered[index]


async def run_profile(args: argparse.Namespace, connection_count: int) -> dict[str, Any]:
    opened = await asyncio.gather(
        *(
            asyncio.wait_for(
                asyncio.open_connection(args.host, args.port),
                timeout=args.connect_timeout,
            )
            for _ in range(connection_count)
        ),
        return_exceptions=True,
    )
    failures = [item for item in opened if isinstance(item, BaseException)]
    connections = [item for item in opened if not isinstance(item, BaseException)]
    if failures:
        for _, writer in connections:
            writer.close()
        await asyncio.gather(
            *(writer.wait_closed() for _, writer in connections),
            return_exceptions=True,
        )
        raise RuntimeError(
            f"could not establish all {connection_count} connections "
            f"({len(failures)} failed; first: {failures[0]})"
        )

    for _, writer in connections:
        sock = writer.get_extra_info("socket")
        if sock is not None:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    stats = RunStats()
    measurement_start = time.perf_counter() + args.warmup_seconds
    measurement_end = measurement_start + args.duration_seconds
    rng = random.Random(args.seed)
    tasks = [
        asyncio.create_task(
            run_worker(
                reader,
                writer,
                stats,
                measurement_start,
                measurement_end,
                args.request_timeout,
                args.sample_capacity,
                rng,
            )
        )
        for reader, writer in connections
    ]

    await asyncio.sleep(args.warmup_seconds + args.duration_seconds)
    for task in tasks:
        if not task.done():
            task.cancel()
    await asyncio.gather(*tasks, return_exceptions=True)

    measured_seconds = args.duration_seconds
    return {
        "profile": "keep_alive",
        "connections_configured": connection_count,
        "connections_established": len(connections),
        "duration_seconds": measured_seconds,
        "warmup_seconds": args.warmup_seconds,
        "completed_requests": stats.completed,
        "requests_per_second": stats.completed / measured_seconds,
        "errors": stats.errors + stats.warmup_errors,
        "measured_errors": stats.errors,
        "warmup_errors": stats.warmup_errors,
        "latency_ms": {
            "mean": (
                stats.total_latency_ms / stats.completed if stats.completed else None
            ),
            "p50": percentile(stats.samples_ms, 0.50),
            "p99": percentile(stats.samples_ms, 0.99),
            "p999": percentile(stats.samples_ms, 0.999),
            "sample_count": len(stats.samples_ms),
            "sample_capacity": args.sample_capacity,
        },
        "error_examples": stats.error_examples,
    }


async def run_churn_worker(
    args: argparse.Namespace,
    stats: RunStats,
    sample_rng: random.Random,
    attempts: int,
    next_attempt: list[int],
) -> None:
    while True:
        if next_attempt[0] >= attempts:
            return
        next_attempt[0] += 1
        started = time.perf_counter()
        writer: asyncio.StreamWriter | None = None
        phase = "connect"
        try:
            reader, writer = await asyncio.wait_for(
                asyncio.open_connection(args.host, args.port),
                timeout=args.connect_timeout,
            )
            stats.connections_established += 1
            sock = writer.get_extra_info("socket")
            if sock is not None:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            phase = "write request"
            writer.write(REQUEST.replace(b"keep-alive", b"close"))
            await asyncio.wait_for(writer.drain(), timeout=args.request_timeout)
            phase = "read response headers"
            status, headers = await read_response(reader, args.request_timeout)
            if status != 200:
                raise ValueError(f"health endpoint returned status {status}")
            phase = "read response body and close"
            await read_response_body(
                reader,
                headers,
                args.request_timeout,
                EXPECTED_BODY,
                expect_close=True,
            )
            record_success(
                stats,
                started,
                time.perf_counter(),
                args.sample_capacity,
                sample_rng,
            )
        except (asyncio.TimeoutError, OSError, ValueError, asyncio.IncompleteReadError) as error:
            stats.errors += 1
            if len(stats.error_examples) < 5:
                stats.error_examples.append(f"{phase}: {type(error).__name__}: {error}")
        finally:
            if writer is not None:
                writer.close()
                try:
                    await writer.wait_closed()
                except OSError:
                    pass


async def run_churn_profile(args: argparse.Namespace) -> dict[str, Any]:
    stats = RunStats()
    started = time.perf_counter()
    next_attempt = [0]
    workers = min(args.churn_concurrency, args.churn_requests)
    rng = random.Random(args.seed)
    await asyncio.gather(
        *(
            run_churn_worker(
                args,
                stats,
                rng,
                args.churn_requests,
                next_attempt,
            )
            for _ in range(workers)
        )
    )
    elapsed = time.perf_counter() - started
    return {
        "profile": "connection_churn",
        "connections_configured": args.churn_concurrency,
        "connections_established": stats.connections_established,
        "connections_attempted": args.churn_requests,
        "duration_seconds": elapsed,
        "warmup_seconds": 0,
        "completed_requests": stats.completed,
        "requests_per_second": stats.completed / elapsed if elapsed else 0,
        "errors": stats.errors,
        "measured_errors": stats.errors,
        "warmup_errors": 0,
        "latency_ms": {
            "mean": stats.total_latency_ms / stats.completed if stats.completed else None,
            "p50": percentile(stats.samples_ms, 0.50),
            "p99": percentile(stats.samples_ms, 0.99),
            "p999": percentile(stats.samples_ms, 0.999),
            "sample_count": len(stats.samples_ms),
            "sample_capacity": args.sample_capacity,
        },
        "error_examples": stats.error_examples,
    }


async def run_slow_reader(
    args: argparse.Namespace,
    body: bytes,
) -> tuple[float, str | None, bool, int]:
    writer: asyncio.StreamWriter | None = None
    started = time.perf_counter()
    connected = False
    sleep_count = 0
    try:
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection(args.host, args.port),
            timeout=args.connect_timeout,
        )
        connected = True
        sock = writer.get_extra_info("socket")
        if sock is not None:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            sock.setsockopt(
                socket.SOL_SOCKET,
                socket.SO_RCVBUF,
                args.slow_reader_receive_buffer_bytes,
            )

        request_headers = (
            b"POST /echo HTTP/1.1\r\n"
            b"Host: localhost\r\n"
            b"Content-Type: application/octet-stream\r\n"
            b"Content-Length: "
            + str(len(body)).encode("ascii")
            + b"\r\nConnection: close\r\n\r\n"
        )
        writer.write(request_headers)
        await asyncio.wait_for(writer.drain(), timeout=args.request_timeout)
        writer.write(body)
        await asyncio.wait_for(writer.drain(), timeout=args.request_timeout)

        status, headers = await read_response(reader, args.request_timeout)
        if status != 200:
            raise ValueError(f"echo endpoint returned status {status}")
        sleep_count = await read_response_body(
            reader,
            headers,
            args.request_timeout,
            body,
            expect_close=True,
            slow_chunk_bytes=args.slow_reader_chunk_bytes,
            slow_delay_seconds=args.slow_reader_delay_ms / 1000.0,
        )
        return time.perf_counter() - started, None, connected, sleep_count
    except (
        asyncio.TimeoutError,
        OSError,
        ValueError,
        asyncio.IncompleteReadError,
    ) as error:
        return (
            time.perf_counter() - started,
            f"{type(error).__name__}: {error}",
            connected,
            sleep_count,
        )
    finally:
        if writer is not None:
            writer.close()
            try:
                await writer.wait_closed()
            except OSError:
                pass


async def run_slow_reader_profile(args: argparse.Namespace) -> dict[str, Any]:
    body = bytes(index % 251 for index in range(args.slow_reader_body_bytes))
    slow_tasks = [
        asyncio.create_task(run_slow_reader(args, body))
        for _ in range(args.slow_reader_count)
    ]

    fast_connections = await asyncio.gather(
        *(
            asyncio.wait_for(
                asyncio.open_connection(args.host, args.port),
                timeout=args.connect_timeout,
            )
            for _ in range(args.slow_reader_fast_connections)
        ),
        return_exceptions=True,
    )
    fast_failures = [
        result for result in fast_connections if isinstance(result, BaseException)
    ]
    connections = [
        result for result in fast_connections if not isinstance(result, BaseException)
    ]
    if fast_failures:
        for _, writer in connections:
            writer.close()
        await asyncio.gather(
            *(writer.wait_closed() for _, writer in connections),
            return_exceptions=True,
        )
        for task in slow_tasks:
            task.cancel()
        await asyncio.gather(*slow_tasks, return_exceptions=True)
        raise RuntimeError(
            f"could not establish fast health connections for slow-reader profile "
            f"({len(fast_failures)} failed; first: {fast_failures[0]})"
        )

    for _, writer in connections:
        sock = writer.get_extra_info("socket")
        if sock is not None:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    stats = RunStats()
    measurement_start = time.perf_counter() + args.warmup_seconds
    measurement_end = measurement_start + args.duration_seconds
    rng = random.Random(args.seed)
    fast_tasks = [
        asyncio.create_task(
            run_worker(
                reader,
                writer,
                stats,
                measurement_start,
                measurement_end,
                args.request_timeout,
                args.sample_capacity,
                rng,
            )
        )
        for reader, writer in connections
    ]

    try:
        await asyncio.sleep(args.warmup_seconds + args.duration_seconds)
        for task in fast_tasks:
            if not task.done():
                task.cancel()
        await asyncio.gather(*fast_tasks, return_exceptions=True)
        slow_results = await asyncio.gather(*slow_tasks)
    except BaseException:
        for task in fast_tasks + slow_tasks:
            if not task.done():
                task.cancel()
        await asyncio.gather(*fast_tasks, *slow_tasks, return_exceptions=True)
        raise

    slow_durations = [duration for duration, _, _, _ in slow_results]
    slow_errors = [error for _, error, _, _ in slow_results if error is not None]
    established_slow = sum(connected for _, _, connected, _ in slow_results)
    slow_sleep_count = sum(count for _, _, _, count in slow_results)
    errors = stats.errors + stats.warmup_errors + len(slow_errors)
    return {
        "profile": "slow_readers_with_fast_health",
        "connections_configured": (
            args.slow_reader_count + args.slow_reader_fast_connections
        ),
        "connections_established": (
            len(connections)
            + established_slow
        ),
        "duration_seconds": args.duration_seconds,
        "warmup_seconds": args.warmup_seconds,
        "completed_requests": stats.completed,
        "requests_per_second": stats.completed / args.duration_seconds,
        "errors": errors,
        "measured_errors": stats.errors + len(slow_errors),
        "warmup_errors": stats.warmup_errors,
        "latency_ms": {
            "mean": (
                stats.total_latency_ms / stats.completed if stats.completed else None
            ),
            "p50": percentile(stats.samples_ms, 0.50),
            "p99": percentile(stats.samples_ms, 0.99),
            "p999": percentile(stats.samples_ms, 0.999),
            "sample_count": len(stats.samples_ms),
            "sample_capacity": args.sample_capacity,
        },
        "slow_readers": {
            "configured": args.slow_reader_count,
            "succeeded": args.slow_reader_count - len(slow_errors),
            "failed": len(slow_errors),
            "body_bytes_each": len(body),
            "receive_buffer_bytes": args.slow_reader_receive_buffer_bytes,
            "chunk_bytes": args.slow_reader_chunk_bytes,
            "delay_ms": args.slow_reader_delay_ms,
            "delayed_chunks": slow_sleep_count,
            "mean_completion_seconds": (
                sum(slow_durations) / len(slow_durations) if slow_durations else None
            ),
            "latency_seconds": {
                "p50": percentile(slow_durations, 0.50),
                "p99": percentile(slow_durations, 0.99),
                "p999": percentile(slow_durations, 0.999),
            },
            "max_completion_seconds": max(slow_durations, default=None),
            "error_examples": slow_errors[:5],
        },
        "error_examples": stats.error_examples + slow_errors[:5],
    }


def build_metadata(args: argparse.Namespace) -> dict[str, Any]:
    return {
        "tool": "load_http_server.py",
        "tool_version": TOOL_VERSION,
        "started_at_utc": datetime.now(timezone.utc).isoformat(),
        "python_version": platform.python_version(),
        "platform": platform.platform(),
        "processor": platform.processor() or "unknown",
        "logical_cpu_count": os.cpu_count(),
        "target": f"http://{args.host}:{args.port}/health",
        "client_server_placement": args.placement,
        "server_build": args.server_build or "not supplied",
    }


def format_ms(value: float | None) -> str:
    return "n/a" if value is None else f"{value:.3f}"


def print_results(results: dict[str, Any]) -> None:
    print("Profile                            Connections  Requests/s  Errors(m/w)  p50 ms  p99 ms  p999 ms")
    for profile in results["profiles"]:
        latency = profile["latency_ms"]
        print(
            f'{profile["profile"]:<33} '
            f'{profile["connections_established"]:>11}  '
            f'{profile["requests_per_second"]:>10.1f}  '
            f'{profile["measured_errors"]}/{profile["warmup_errors"]:<8}  '
            f'{format_ms(latency["p50"]):>6}  '
            f'{format_ms(latency["p99"]):>6}  '
            f'{format_ms(latency["p999"]):>7}'
        )
        if profile["error_examples"]:
            for example in profile["error_examples"]:
                print(f"  error: {example}")
        if "slow_readers" in profile:
            slow = profile["slow_readers"]
            print(
                f'  slow readers: {slow["succeeded"]}/{slow["configured"]} succeeded; '
                f'mean {slow["mean_completion_seconds"]}s; '
                f'p99={slow["latency_seconds"]["p99"]}s; '
                f'{slow["delayed_chunks"]} delayed chunks; '
                f'chunk={slow["chunk_bytes"]} bytes, delay={slow["delay_ms"]}ms'
            )


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Measure HTTP/1.1 keep-alive throughput and latency on /health."
    )
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument(
        "--connections",
        type=int,
        nargs="+",
        default=[256, 1000, 2500],
        help="sequential keep-alive profile sizes (default: 256 1000 2500)",
    )
    parser.add_argument("--duration-seconds", type=float, default=30.0)
    parser.add_argument("--warmup-seconds", type=float, default=5.0)
    parser.add_argument("--connect-timeout", type=float, default=10.0)
    parser.add_argument("--request-timeout", type=float, default=5.0)
    parser.add_argument("--sample-capacity", type=int, default=200_000)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument(
        "--churn-requests",
        type=int,
        default=0,
        help="number of one-request connections to open and close (disabled by default)",
    )
    parser.add_argument(
        "--churn-concurrency",
        type=int,
        default=32,
        help="maximum simultaneous connection attempts for the churn profile",
    )
    parser.add_argument(
        "--slow-reader-count",
        type=int,
        default=0,
        help="slow /echo clients to run alongside fast /health clients (disabled by default)",
    )
    parser.add_argument("--slow-reader-fast-connections", type=int, default=16)
    parser.add_argument("--slow-reader-body-bytes", type=int, default=256 * 1024)
    parser.add_argument("--slow-reader-receive-buffer-bytes", type=int, default=8192)
    parser.add_argument("--slow-reader-chunk-bytes", type=int, default=1024)
    parser.add_argument("--slow-reader-delay-ms", type=float, default=1.0)
    parser.add_argument(
        "--placement",
        choices=("same-machine", "same-lan", "unknown"),
        default="same-machine",
    )
    parser.add_argument("--server-build", default="")
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args()

    if not 1 <= args.port <= 65535:
        parser.error("--port must be between 1 and 65535")
    if not args.connections or any(count < 1 for count in args.connections):
        parser.error("--connections must contain positive integers")
    if args.duration_seconds <= 0 or args.warmup_seconds < 0:
        parser.error("duration must be positive and warmup must not be negative")
    if args.connect_timeout <= 0 or args.request_timeout <= 0:
        parser.error("timeouts must be positive")
    if args.sample_capacity < 1:
        parser.error("--sample-capacity must be positive")
    if args.churn_requests < 0 or args.churn_concurrency < 1:
        parser.error("--churn-requests must be non-negative and --churn-concurrency positive")
    if args.slow_reader_count < 0:
        parser.error("--slow-reader-count must be non-negative")
    if args.slow_reader_count and args.slow_reader_fast_connections < 1:
        parser.error("--slow-reader-fast-connections must be positive when slow readers are enabled")
    if not 1 <= args.slow_reader_body_bytes <= MAX_RESPONSE_BODY_BYTES - 1024:
        parser.error("--slow-reader-body-bytes must be between 1 and 1047552")
    if args.slow_reader_chunk_bytes < 1:
        parser.error("--slow-reader-chunk-bytes must be positive")
    if args.slow_reader_receive_buffer_bytes < 1024:
        parser.error("--slow-reader-receive-buffer-bytes must be at least 1024")
    if args.slow_reader_delay_ms < 0:
        parser.error("--slow-reader-delay-ms must not be negative")
    return args


async def run(args: argparse.Namespace) -> int:
    results: dict[str, Any] = {
        "metadata": build_metadata(args),
        "profiles": [],
    }
    for count in args.connections:
        print(
            f"Running {count} keep-alive connections for "
            f"{args.duration_seconds:g}s after {args.warmup_seconds:g}s warm-up...",
            flush=True,
        )
        results["profiles"].append(await run_profile(args, count))

    if args.churn_requests:
        print(
            f"Running {args.churn_requests} churn connections "
            f"(max concurrency {args.churn_concurrency})...",
            flush=True,
        )
        results["profiles"].append(await run_churn_profile(args))

    if args.slow_reader_count:
        print(
            f"Running {args.slow_reader_count} slow /echo readers alongside "
            f"{args.slow_reader_fast_connections} /health keep-alive clients...",
            flush=True,
        )
        results["profiles"].append(await run_slow_reader_profile(args))

    print_results(results)
    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(
            json.dumps(results, indent=2) + "\n",
            encoding="utf-8",
        )
        print(f"JSON results: {args.json_out}")

    error_count = sum(profile["errors"] for profile in results["profiles"])
    return 1 if error_count else 0


def main() -> int:
    args = parse_args()
    try:
        return asyncio.run(run(args))
    except (OSError, RuntimeError) as error:
        print(f"Load test failed: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
