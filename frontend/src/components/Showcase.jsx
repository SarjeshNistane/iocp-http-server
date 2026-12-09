import { useState } from "react";
import { AnimatePresence, motion } from "framer-motion";
import { ViewHead, ROUTES } from "./Views.jsx";

const EASE_OUT = [0.22, 1, 0.36, 1];
const container = { hidden: {}, show: { transition: { staggerChildren: 0.06 } } };
const rise = {
  hidden: { opacity: 0, y: 14 },
  show: { opacity: 1, y: 0, transition: { duration: 0.45, ease: EASE_OUT } },
};

const FEATURES = [
  {
    id: "iocp", title: "Windows IOCP completion ports",
    what: "One I/O completion port per server. The kernel queues a packet whenever any overlapped operation finishes; worker threads dequeue and process them.",
    why: "Thousands of sockets can be served by a small, fixed thread pool — threads never block on network I/O, only on the kernel queue.",
    how: "CreateIoCompletionPort + GetQueuedCompletionStatus in src/io_context.cpp; sockets associate once, operations complete asynchronously.",
    view: "architecture", viewLabel: "See the System map",
    target: ".pipeline",
  },
  {
    id: "async", title: "Asynchronous network I/O",
    what: "AcceptEx, WSARecv and WSASend are all posted overlapped. The server never waits on a socket: it reacts to completions.",
    why: "A slow client can't stall a worker thread. Memory stays bounded because each connection owns fixed buffers.",
    how: "IoOperation (OVERLAPPED) per operation in src/connection.cpp; per-connection completion mutex serializes its handling.",
    view: "architecture", viewLabel: "Trace a request",
    target: ".sim-panel",
  },
  {
    id: "workers", title: "Worker thread pool",
    what: "A fixed pool (one worker per logical core by default) drains the completion queue and runs handlers.",
    why: "Thread count is predictable and CPU-bound work is bounded — no thread-per-connection explosion under load.",
    how: "std::thread pool started in src/server.cpp; watch the modules on the Overview light up as workers complete requests.",
    view: "overview", viewLabel: "Watch the worker queue",
    target: ".worker-grid",
  },
  {
    id: "http", title: "HTTP/1.1 handling",
    what: "An incremental parser for request lines, headers, Content-Length and chunked bodies — fragmented and pipelined requests parse correctly.",
    why: "Real clients fragment traffic arbitrarily; the parser is a resumable state machine, not a buffer-and-hope splitter.",
    how: "src/http_parser.cpp with hard limits (16 KiB headers, 1 MiB body) and RFC-strict framing checks (400/413/431).",
    view: "routes", viewLabel: "Inspect the routes",
    target: ".data-table",
  },
  {
    id: "routing", title: "Routing & endpoint management",
    what: "Exact-match routing on method + path (query stripped), HEAD→GET fallback, 404 for unknown paths, 405 + Allow for wrong methods.",
    why: "Predictable dispatch and honest status codes — the same contract curl and browsers already expect.",
    how: "src/router.cpp; try POST /health in the tester to see 405.",
    view: "routes", viewLabel: "Open Routes",
    target: ".data-table",
  },
  {
    id: "conn", title: "Connection management",
    what: "Keep-alive sockets recycle after each response; queued output is bounded (2 MiB) and partial sends resume correctly.",
    why: "One TCP connection carries many requests without per-request handshake cost, and slow clients can't grow memory without bound.",
    how: "Per-connection send queue + parser state in src/connection.cpp.",
    view: "overview", viewLabel: "See connections live",
    target: ".led-row",
  },
  {
    id: "observe", title: "Performance monitoring",
    what: "Lifetime counters by route and status, derived req/s and throughput, plus Win32 process CPU/RSS/thread/handle telemetry.",
    why: "You can tell what the server did, when, and what it cost — without attaching a debugger.",
    how: "GET /api/status (src/main.cpp) aggregates server counters with GetProcessTimes / GetProcessMemoryInfo.",
    view: "performance", viewLabel: "Open Performance",
    target: ".perf-grid",
  },
  {
    id: "load", title: "Load testing",
    what: "A browser-side burst generator (concurrency × total) with p50/p95/p99 latency and error accounting.",
    why: "Quick smoke evidence that the async model behaves under parallel load, straight from the page you are reading.",
    how: "BenchmarkView issues real fetches against the backend; latencies are measured by this tab, labelled as such.",
    view: "benchmark", viewLabel: "Run a burst",
    target: ".bench-layout",
  },
  {
    id: "log", title: "Request logging",
    what: "Every handled request is recorded (seq, time, method, target, status, sizes) into a 120-entry ring buffer at GET /api/events.",
    why: "The feed is not decoration: it is the server's own record, which is why your curl commands appear in it.",
    how: "Bounded ring in src/server.cpp, recorded under the metrics lock after each response is generated.",
    view: "events", viewLabel: "Open the event log",
    target: ".data-table",
  },
  {
    id: "errors", title: "Error handling",
    what: "Malformed input gets precise 4xx codes; handler exceptions become 500s; a throwing completion closes only its connection, never a worker.",
    why: "Bad input can't wedge the pool, and failures surface as protocol answers instead of hangs.",
    how: "Parser rejects with status codes; IoContext::dispatch_one catches and closes the offending connection.",
    view: "routes", viewLabel: "Probe a 404",
    target: ".route-bars",
  },
];

function FeatureCard({ feature, onNav }) {
  const [open, setOpen] = useState(false);
  return (
    <motion.div
      className={`feature-card${open ? " is-open" : ""}`}
      whileHover={{ y: -2 }}
      transition={{ type: "spring", stiffness: 360, damping: 28 }}
    >
      <motion.button
        type="button"
        className="feature-card__head"
        style={{ minHeight: 44 }}
        aria-expanded={open}
        whileTap={{ scale: 0.99 }}
        onClick={() => setOpen((o) => !o)}
      >
        <span>{feature.title}</span>
        <span aria-hidden="true">{open ? "−" : "+"}</span>
      </motion.button>
      <AnimatePresence initial={false}>
        {open && (
          <motion.div
            className="feature-card__body"
            initial={{ height: 0, opacity: 0 }}
            animate={{ height: "auto", opacity: 1 }}
            exit={{ height: 0, opacity: 0 }}
            transition={{ duration: 0.28, ease: EASE_OUT }}
          >
            <p><strong>What it does.</strong> {feature.what}</p>
            <p><strong>Why it matters.</strong> {feature.why}</p>
            <p><strong>How here.</strong> {feature.how}</p>
            <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav(feature.view)}>
              {feature.viewLabel} →
            </button>
          </motion.div>
        )}
      </AnimatePresence>
    </motion.div>
  );
}

export function ProjectView({ onNav, onStartTour }) {
  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead
        title="Project overview"
        sub="A Windows C++20 HTTP/1.1 server built directly on I/O Completion Ports — no framework, no third-party libraries. This page explains it; every claim below maps to code in src/ or behaviour you can observe live."
      >
        <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} variants={rise} onClick={onStartTour}>
          Start guided tour
        </motion.button>
      </ViewHead>

      <motion.section className="panel" variants={rise} aria-label="What this project is">
        <div className="panel-head"><div><h2>The short version</h2></div></div>
        <p className="prose">
          <strong>IOCP</strong> stands for <strong>I/O Completion Ports</strong> — Windows' scalable asynchronous I/O
          mechanism. Instead of a thread blocking on every socket, the application posts overlapped operations
          (accept, receive, send) and the kernel notifies a small pool of worker threads through a single queue
          when work completes. This server is a from-scratch HTTP/1.1 implementation on that model: pre-posted
          <code> AcceptEx</code> accepts, overlapped <code>WSARecv</code>/<code>WSASend</code>, an incremental
          HTTP parser, and exact-match routing — all in dependency-free C++20.
        </p>
        <p className="prose">
          It was built to answer a concrete question: <em>how does a server stay responsive to thousands of
          connections without a thread per connection?</em> The answer this codebase demonstrates is the completion
          model — threads work only when there is completed work, and the kernel does the waiting.
        </p>
        <dl className="spec-list tabular">
          <div><dt>Platform</dt><dd>Windows 10/11 · WinSock2</dd></div>
          <div><dt>I/O model</dt><dd>IOCP · AcceptEx · WSARecv · WSASend</dd></div>
          <div><dt>Threading</dt><dd>Fixed worker pool (logical cores by default)</dd></div>
          <div><dt>HTTP</dt><dd>1.1 · keep-alive · chunked · pipelining-safe</dd></div>
          <div><dt>Limits</dt><dd>16 KiB headers · 1 MiB body · 120-event log ring</dd></div>
          <div><dt>Dependencies</dt><dd>None (C++ standard library + Winsock only)</dd></div>
        </dl>
      </motion.section>

      <motion.section className="panel" variants={rise} aria-label="How a request flows">
        <div className="panel-head"><div><h2>How a request flows</h2><p className="panel-sub">The same journey the System map simulator plays back for one real request.</p></div></div>
        <ol className="flow-list">
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Accept.</strong> A pre-posted AcceptEx completes; the socket is handed to the completion port.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Receive.</strong> An overlapped WSARecv is posted. No thread waits on this socket.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Complete.</strong> Bytes arrive; the kernel queues a completion packet.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Dispatch.</strong> A worker from the pool dequeues it and feeds the incremental parser.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Route.</strong> Method + path (query stripped) dispatch to a handler; HEAD falls back to GET.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Respond.</strong> The serialized response is flushed with overlapped WSASend; keep-alive sockets recycle.</motion.li>
          <motion.li whileHover={{ x: 3 }} transition={{ duration: 0.15 }}><strong>Record.</strong> Counters, route tallies and the event ring are updated under one lock.</motion.li>
        </ol>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("architecture")}>Watch it in the simulator →</button>
      </motion.section>

      <motion.section className="panel" variants={rise} aria-label="Technical features">
        <div className="panel-head"><div><h2>Technical features</h2><p className="panel-sub">Verified against the source — expand any card for the implementation and where to watch it live.</p></div></div>
        <div className="feature-grid">
          {FEATURES.map((f) => <FeatureCard key={f.id} feature={f} onNav={onNav} />)}
        </div>
      </motion.section>

      <motion.section className="panel" variants={rise} aria-label="Why this implementation matters">
        <div className="panel-head"><div><h2>Why this is interesting</h2><p className="panel-sub">Conceptual comparison — no measured superiority is claimed without benchmark evidence.</p></div></div>
        <div className="table-wrap">
          <table className="data-table compare-table">
            <thead><tr><th></th><th>Thread-per-connection (blocking)</th><th>This server (IOCP completions)</th></tr></thead>
            <tbody>
              <tr><td>Thread creates</td><td>One thread blocks per socket — thousands of idle stacks</td><td>Fixed pool sized to cores; threads block only on the kernel queue</td></tr>
              <tr><td>Waiting</td><td>Each thread parks in recv(); context switches on every wakeup</td><td>Kernel completes operations; workers wake only with finished work</td></tr>
              <tr><td>Slow client impact</td><td>Occupies its thread for the connection's lifetime</td><td>No thread held; the operation simply hasn't completed yet</td></tr>
              <tr><td>Failure isolation</td><td>A hung handler can hold a thread indefinitely</td><td>Completion handling is serialized per connection; exceptions close one socket</td></tr>
            </tbody>
          </table>
        </div>
        <p className="prose">
          The concepts that matter in systems programming are all visible here: event-driven I/O, bounded resources,
          back-pressure through fixed queues, and observability (every request counted, logged and attributable).
          The trade-offs are equally real — Windows-only APIs, and complexity that a thread-per-connection toy
          server never pays. That trade is the lesson.
        </p>
      </motion.section>
    </motion.div>
  );
}

const DOC_SECTIONS = [
  ["introduction", "Introduction"],
  ["run", "How to run"],
  ["endpoints", "Endpoints"],
  ["dashboard", "Using the dashboard"],
  ["load", "Load testing"],
  ["limits", "Known limitations"],
];

function CopyableCode({ code, label = "Copy command" }) {
  const [copied, setCopied] = useState(false);
  const copy = () => {
    navigator.clipboard?.writeText(code).then(() => {
      setCopied(true);
      setTimeout(() => setCopied(false), 1600);
    }).catch(() => {});
  };
  return (
    <div style={{ position: "relative" }}>
      <pre className="doc-code">{code}</pre>
      <motion.button
        type="button"
        className="ghost-btn ghost-btn--sm"
        aria-label={label}
        whileTap={{ scale: 0.95 }}
        onClick={copy}
        style={{
          position: "absolute",
          top: 8,
          right: 8,
          minHeight: 32,
          display: "inline-flex",
          alignItems: "center",
          gap: 6,
        }}
      >
        {copied ? (
          <svg width="14" height="14" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="2.2" aria-hidden="true">
            <path d="M4 10.5l4 4 8-9" strokeLinecap="round" strokeLinejoin="round" />
          </svg>
        ) : (
          <svg width="14" height="14" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="1.8" aria-hidden="true">
            <rect x="7" y="7" width="10" height="10" rx="1.5" />
            <path d="M13 7V4.5A1.5 1.5 0 0 0 11.5 3H4.5A1.5 1.5 0 0 0 3 4.5v7A1.5 1.5 0 0 0 4.5 13H7" />
          </svg>
        )}
        <span>{copied ? "Copied!" : "Copy"}</span>
      </motion.button>
    </div>
  );
}

export function DocsView({ onNav }) {
  const jump = (id) => document.getElementById(`doc-${id}`)?.scrollIntoView({ block: "start", behavior: "smooth" });
  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead title="Documentation" sub="Derived from the repository README and source. If a statement here disagrees with the code, the code wins." />

      <motion.nav className="doc-index" variants={rise} aria-label="Documentation sections">
        {DOC_SECTIONS.map(([id, label]) => (
          <motion.button
            key={id}
            type="button"
            className="filter-pill"
            style={{ minHeight: 44 }}
            whileHover={{ y: -1 }}
            whileTap={{ scale: 0.96 }}
            onClick={() => jump(id)}
          >
            {label}
          </motion.button>
        ))}
      </motion.nav>

      <motion.section className="panel doc-section" variants={rise} id="doc-introduction" aria-label="Introduction">
        <h2>Introduction</h2>
        <p className="prose">
          A zero-dependency C++20 asynchronous HTTP/1.1 server for Windows, built natively on I/O Completion Ports
          and WinSock2, with this live console served by the same process. It demonstrates production-shaped
          concerns — bounded pools, back-pressure, strict protocol parsing, graceful shutdown — in a codebase
          small enough to read end to end.
        </p>
      </motion.section>

      <motion.section className="panel doc-section" variants={rise} id="doc-run" aria-label="How to run">
        <h2>How to run</h2>
        <p className="prose">Requirements: Windows 10+, CMake 3.20+, a C++20 compiler (MinGW-w64 or MSVC 2022), and Node.js 20+ for the frontend build.</p>
        <CopyableCode
          label="Copy build and run commands"
          code={`# 1. Build the frontend (generates web/)
npm --prefix frontend install
npm --prefix frontend run build

# 2. Build the server (MinGW shown; MSVC works too)
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 3. Run — binds 127.0.0.1:8080 by default
.\\build\\http_server.exe            # or pass a port: http_server.exe 9000`}
        />
        <p className="prose">Without step 1 the server still runs API-only and warns at startup; the dashboard routes then return 404.</p>
      </motion.section>

      <motion.section className="panel doc-section" variants={rise} id="doc-endpoints" aria-label="Endpoints">
        <h2>Available endpoints</h2>
        <div className="table-wrap">
          <table className="data-table">
            <thead><tr><th>Method</th><th>Path</th><th>Response</th><th>Notes</th></tr></thead>
            <tbody>
              {ROUTES.map((r) => (
                <tr key={r.path}>
                  <td><span className={`method-tag method-tag--${r.method}`}>{r.method}</span></td>
                  <td className="mono-cell">{r.path}</td>
                  <td className="tabular muted-text">{r.contentType}</td>
                  <td>{r.desc}</td>
                </tr>
              ))}
              <tr>
                <td><span className="method-tag method-tag--POST">POST</span></td>
                <td className="mono-cell">/missing</td>
                <td className="tabular muted-text">404</td>
                <td>Example of the unknown-path behaviour (any unregistered path behaves the same).</td>
              </tr>
            </tbody>
          </table>
        </div>
        <p className="prose">Wrong method on a known path returns <strong>405</strong> with an <code>Allow</code> header. HEAD falls back to GET handlers with an empty body. Query strings are stripped before routing.</p>
        <CopyableCode
          label="Copy curl examples"
          code={`curl -i http://127.0.0.1:8080/health
curl -i -X POST http://127.0.0.1:8080/echo -d '{"message":"hello iocp"}'
curl -i http://127.0.0.1:8080/api/status`}
        />
      </motion.section>

      <motion.section className="panel doc-section" variants={rise} id="doc-dashboard" aria-label="Using the dashboard">
        <h2>Using the dashboard</h2>
        <ul className="doc-list">
          <li><strong>Overview</strong> is the live front panel: counters, worker modules, traffic chart and the request log.</li>
          <li><strong>Fire 25 test hits</strong> sends clean 2xx-route traffic so you can watch every panel react; <strong>Probe a 404</strong> (in the log panel) deliberately adds one error.</li>
          <li><strong>Test route</strong> opens the request tester; results link back to their event sequence in the log.</li>
          <li><strong>Ctrl+K</strong> opens the command palette. The <strong>?</strong> button explains every metric.</li>
          <li><strong>LIVE</strong> means this tab is reading the local <code>http_server.exe</code>. <strong>DEMO</strong> means no backend answered and values are simulated in-browser — always labelled.</li>
        </ul>
      </motion.section>

      <motion.section className="panel doc-section" variants={rise} id="doc-load" aria-label="Load testing">
        <h2>Load testing</h2>
        <p className="prose">
          The Load test view fires a configurable burst (concurrency 1–50, up to 500 requests) from this browser tab
          and reports throughput plus p50/p95/p99 round-trip latency. Those latencies are browser-measured
          (network + server), not server-internal timings. For heavier, repeatable tests use the script in
          <code> tests/load_http_server.py</code> (see <code>tests/LOAD_TESTING.md</code>). No performance-superiority
          claim is made anywhere in this project without such a run behind it.
        </p>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("benchmark")}>Open the load test →</button>
      </motion.section>

      <motion.section className="panel doc-section" variants={rise} id="doc-limits" aria-label="Known limitations">
        <h2>Known limitations</h2>
        <ul className="doc-list">
          <li><strong>Windows only</strong> — the I/O core is IOCP/WinSock2 by design.</li>
          <li><strong>Plain HTTP only</strong> — no TLS termination.</li>
          <li><strong>Methods:</strong> GET, HEAD and POST; anything else is rejected at parse time (501).</li>
          <li><strong>Origin-form targets only</strong> (absolute-form rejected); HTTP/1.0 requests get 505.</li>
          <li><strong>Limits:</strong> 16 KiB request headers, 1 MiB body, 2 MiB queued output per connection, 120-entry event ring.</li>
          <li><strong>Telemetry sampling:</strong> process metrics are sampled per request to <code>/api/status</code> (cached 250 ms), not pushed.</li>
          <li><strong>Demo mode</strong> on static hosting simulates every value in the browser.</li>
        </ul>
      </motion.section>
    </motion.div>
  );
}

export const TOUR_STEPS = [
  { view: "overview", target: ".led-row", title: "Live counters", body: "These LED wells show real server counters (LIVE) or labelled simulation (DEMO). Poll every second; figures tween between polls." },
  { view: "overview", target: ".worker-grid", title: "Worker modules", body: "One module per IOCP worker thread. A module lights when a request completed on it in the last 2.5 seconds — try Fire 25 test hits in the rail." },
  { view: "overview", target: ".chart-well", title: "Traffic oscilloscope", body: "Requests/s, bytes/s or errors/s derived between polls. Hover or arrow-key through samples; spikes are bursts." },
  { view: "overview", target: ".logprinter__strip", title: "Request log", body: "The server's own event ring (GET /api/events). Curl the server from a terminal and watch your lines print here." },
  { view: "architecture", target: ".pipeline", title: "System map", body: "The request lifecycle: AcceptEx → IOCP queue → parser → router → WSASend. Click any stage for its code." },
  { view: "architecture", target: ".sim-panel", title: "Lifecycle simulator", body: "Run a real request stage by stage, or auto-play it. The final step executes against the backend and reports its true status, size and sequence number." },
  { view: "routes", target: ".data-table", title: "Route explorer", body: "Every implemented endpoint, its live hit count, and an inspector with example requests. Test buttons fire safe probes." },
  { view: "benchmark", target: ".bench-layout", title: "Load test", body: "Browser-side bursts with p50/p95/p99 latency. Watch the worker modules and log react on the Overview afterwards." },
  { view: "performance", target: ".perf-grid", title: "Performance", body: "Connections, CPU and throughput over time, plus the lifetime status distribution — all from server counters." },
  { view: "project", target: ".feature-grid", title: "Technical features", body: "Each capability verified against the source, with where to watch it working. Start here for the full story." },
];

export function TourOverlay({ step, index, total, onNext, onPrev, onExit }) {
  if (!step) return null;
  return (
    <motion.div
      className="tour-card"
      role="dialog"
      aria-label="Guided tour"
      initial={{ opacity: 0, y: 16 }}
      animate={{ opacity: 1, y: 0 }}
      exit={{ opacity: 0, y: 12 }}
      transition={{ type: "spring", stiffness: 320, damping: 30 }}
    >
      <div className="tour-card__head">
        <span className="tabular">STEP {index + 1} / {total}</span>
        <button className="icon-btn-sm" type="button" onClick={onExit} aria-label="Exit tour">×</button>
      </div>
      <h2>{step.title}</h2>
      <p>{step.body}</p>
      <div className="tour-card__dots" aria-hidden="true">
        {Array.from({ length: total }, (_, i) => (
          <span key={i} className={`tour-dot${i === index ? " is-on" : ""}`} />
        ))}
      </div>
      <div className="tour-card__actions">
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={onPrev} disabled={index === 0}>Previous</button>
        {index < total - 1 ? (
          <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} onClick={onNext}>Next</motion.button>
        ) : (
          <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} onClick={onExit}>Finish tour</motion.button>
        )}
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={onExit}>Skip tour</button>
      </div>
    </motion.div>
  );
}
