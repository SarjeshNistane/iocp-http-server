# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
aims to follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Repository polish: MIT `LICENSE`, `CONTRIBUTING.md`, `SECURITY.md`,
  GitHub issue/PR templates, Dependabot, `.editorconfig`, and a Windows
  CI workflow (C++ build + CTest, frontend build) alongside the existing
  GitHub Pages deployment.

### Fixed

- MSVC build failure in CI: `src/server.cpp` used `std::sort` without
  including `<algorithm>` (previously masked by transitive includes).

## [1.0.0] - 2026-12-09

Initial public release: a zero-dependency C++20 HTTP/1.1 server on Windows
IOCP (`AcceptEx`/`WSARecv`/`WSASend`) with a live operations console.

### Added

- Async IOCP engine with per-operation overlapped contexts and graceful
  shutdown on console control events.
- Incremental HTTP/1.1 parser: `GET`/`HEAD`/`POST`, keep-alive, pipelining,
  `Content-Length` and chunked bodies, bounded header/body/chunk limits.
- Exact-match router with `HEAD`→`GET` fallback, `404`/`501` handling.
- Live operations console (React + Vite, served from `web/` by the same
  process): request/byte/error charts, process CPU/memory/thread/handle
  meters, live event feed, per-route & per-status breakdowns, route tester,
  traffic generator, browser load benchmark, `Ctrl+K` command palette.
- JSON APIs: `GET /health`, `GET /api/status`, `GET /api/events`,
  `POST /echo`.
- Demo Simulation Mode when the console is deployed statically to
  GitHub Pages, plus four CTest suites and a Python load-test script.
