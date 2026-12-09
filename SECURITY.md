# Security policy

## Supported versions

Only the latest commit on `main` is supported with security fixes.

## Reporting a vulnerability

Please **do not** open a public issue for security problems. Instead, use
GitHub's private vulnerability reporting:

**Security → Report a vulnerability** on this repository
(https://github.com/SarjeshNistane/iocp-http-server/security/advisories/new)

or email the maintainer via the address on the GitHub profile. Include
what you found, the affected component (`http_parser`, `connection`,
`io_context`, …), a proof of concept if you have one, and the impact you
expect. You should get an acknowledgement within a few days.

## Scope & hardening notes

This is a learning/reference-grade HTTP/1.1 server, not a production
edge server. Relevant hardening already in place:

- **Bounded memory everywhere:** 16 KiB max headers, 1 MiB max body,
  100 max header fields, 64 KiB max chunked metadata, 2 MiB max queued
  output per connection — oversized input is rejected, not buffered.
- **Loopback by default:** the server binds `127.0.0.1:8080` unless you
  pass a different port; no TLS is implemented.
- **No dependencies** in the C++ backend beyond the Windows SDK
  (`ws2_32`, `mswsock`, `psapi`).

Please don't expose it directly to the public internet, and treat anything
it serves (including `/api/status` process metrics) as local-tooling data.
