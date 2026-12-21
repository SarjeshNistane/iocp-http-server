import { Fragment, useEffect, useMemo, useRef, useState } from "react";
import { AnimatePresence, motion } from "framer-motion";
import { BenchChart } from "./charts.jsx";
import { POLL_PATHS } from "../lib/useServer.js";
import { clock, fmtBytes, num, statusClass } from "../lib/format.js";

const EASE_OUT = [0.22, 1, 0.36, 1];
const container = { hidden: {}, show: { transition: { staggerChildren: 0.06 } } };
const rise = {
  hidden: { opacity: 0, y: 14 },
  show: { opacity: 1, y: 0, transition: { duration: 0.45, ease: EASE_OUT } },
};

export const ROUTES = [
  { method: "GET", path: "/health", contentType: "application/json", desc: "Liveness probe." },
  { method: "GET", path: "/api/status", contentType: "application/json", desc: "Live counters, process metrics and server info." },
  { method: "GET", path: "/api/events", contentType: "application/json", desc: "Ring buffer of the last 120 handled requests." },
  { method: "GET", path: "/api/connections", contentType: "application/json", desc: "Snapshot of open TCP sockets with age and byte counters." },
  { method: "POST", path: "/echo", contentType: "application/octet-stream", desc: "Echoes the request body back unchanged (max 1 MiB)." },
  { method: "GET", path: "/", contentType: "text/html", desc: "This console." },
];

export function ViewHead({ title, sub, children }) {
  return (
    <motion.div className="view-head" variants={rise}>
      <div>
        <h1>{title}</h1>
        <p className="view-sub">{sub}</p>
      </div>
      {children && <div className="view-head__actions">{children}</div>}
    </motion.div>
  );
}

export function EventsView({
  events, mode, hidePolls, setHidePolls, feedPaused, onToggleFeedPause, bufferedCount,
  onFire, highlightSeq, onExport, announce,
}) {
  const [search, setSearch] = useState("");
  const [cls, setCls] = useState("all");
  const [selectedSeq, setSelectedSeq] = useState(null);
  const rowRefs = useRef(new Map());

  useEffect(() => {
    if (highlightSeq != null) {
      const el = rowRefs.current.get(highlightSeq);
      el?.scrollIntoView({ block: "center", behavior: "smooth" });
    }
  }, [highlightSeq]);

  const filtered = useMemo(() => {
    const q = search.trim().toLowerCase();
    return events.filter((e) => {
      if (hidePolls && POLL_PATHS.has(e.target)) return false;
      if (cls === "2xx" && !(e.status >= 200 && e.status < 300)) return false;
      if (cls === "4xx" && !(e.status >= 400 && e.status < 500)) return false;
      if (cls === "5xx" && !(e.status >= 500)) return false;
      if (q && !`${e.method} ${e.target} ${e.status}`.toLowerCase().includes(q)) return false;
      return true;
    });
  }, [events, hidePolls, cls, search]);

  function clearFilters() {
    setSearch("");
    setCls("all");
    setHidePolls(false);
    announce?.("Event filters cleared.");
  }

  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead
        title="Event log"
        sub={mode === "live"
          ? "Every request the server has handled, newest first. This is the server's own record (last 120 requests)."
          : "Simulated requests generated in your browser, newest first. Start http_server.exe locally for the real record."}
      >
        <button className="ghost-btn" type="button" aria-pressed={feedPaused} onClick={onToggleFeedPause}>
          {feedPaused ? `Resume feed${bufferedCount ? ` (+${bufferedCount})` : ""}` : "Pause feed"}
        </button>
        <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} onClick={() => onFire(25, false)}>
          Fire 25 test hits
        </motion.button>
      </ViewHead>

      <motion.div className="toolbar" variants={rise}>
        <div className="search-field">
          <svg viewBox="0 0 20 20" aria-hidden="true"><circle cx="8.5" cy="8.5" r="5.5" /><path d="M12.5 12.5L17 17" /></svg>
          <input
            type="search"
            placeholder="Filter by method, path or status…"
            aria-label="Filter events"
            value={search}
            onChange={(e) => setSearch(e.target.value)}
          />
        </div>
        <div className="filter-pills" role="group" aria-label="Filter by status class">
          {["all", "2xx", "4xx", "5xx"].map((c) => (
            <button
              key={c}
              type="button"
              className={`filter-pill${cls === c ? " is-active" : ""}`}
              aria-pressed={cls === c}
              onClick={() => setCls(c)}
            >
              {c === "all" ? "All" : c}
            </button>
          ))}
        </div>
        <label className="check-label">
          <input type="checkbox" checked={hidePolls} onChange={(e) => setHidePolls(e.target.checked)} /> Hide polls
        </label>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={clearFilters}>Clear filters</button>
        <span className="toolbar__count tabular">{filtered.length} of {events.length} events</span>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={onExport}>Export CSV</button>
      </motion.div>

      <AnimatePresence>
        {hidePolls && (
          <motion.p
            className="panel-sub"
            initial={{ opacity: 0, height: 0 }}
            animate={{ opacity: 1, height: "auto" }}
            exit={{ opacity: 0, height: 0 }}
            transition={{ duration: 0.2, ease: EASE_OUT }}
          >
            Dashboard polls are hidden — sequence numbers will show gaps. That is expected, not data loss.
          </motion.p>
        )}
      </AnimatePresence>

      <AnimatePresence>
        {selectedSeq != null && (() => {
          const ev = filtered.find((item) => item.seq === selectedSeq) || events.find((item) => item.seq === selectedSeq);
          if (!ev) return null;
          return (
            <motion.div
              key={ev.seq}
              className="sim-result tabular"
              initial={{ opacity: 0, y: -8 }}
              animate={{ opacity: 1, y: 0 }}
              exit={{ opacity: 0, y: -8 }}
              transition={{ duration: 0.2, ease: EASE_OUT }}
              aria-live="polite"
            >
              <span><em>SEQ</em><strong>#{ev.seq}</strong></span>
              <span><em>METHOD</em><strong>{ev.method}</strong></span>
              <span><em>TARGET</em><strong>{ev.target}</strong></span>
              <span><em>STATUS</em><strong>{ev.status}</strong></span>
              <span><em>REQ BODY</em><strong>{ev.requestBodyBytes ? fmtBytes(ev.requestBodyBytes) : "0 B"}</strong></span>
              <span><em>RESPONSE</em><strong>{fmtBytes(ev.responseBytes)}</strong></span>
              <span><em>HANDLER</em><strong>{ev.durationUs != null ? `${(ev.durationUs / 1000).toFixed(2)} ms` : "—"}</strong></span>
              <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => setSelectedSeq(null)}>
                Close
              </button>
            </motion.div>
          );
        })()}
      </AnimatePresence>

      <motion.section className="panel panel--flush" variants={rise} aria-label="Server events table">
        <div className="table-wrap">
          <table className="data-table">
            <thead>
              <tr><th>Time</th><th>Seq</th><th>Method</th><th>Target</th><th>Status</th><th className="num-col">Req body</th><th className="num-col">Response</th><th className="num-col">Handler</th></tr>
            </thead>
            <tbody>
              {filtered.length === 0 ? (
                <tr><td colSpan="8" className="empty-cell">
                  No events match. {mode === "live" ? "Traffic from any client — curl, another tab, the load test — shows up here." : "Demo events are generated with each poll."}
                </td></tr>
              ) : (
                <AnimatePresence initial={false}>
                  {filtered.slice(0, 120).map((e) => (
                    <motion.tr
                      key={e.seq}
                      ref={(el) => { if (el) rowRefs.current.set(e.seq, el); else rowRefs.current.delete(e.seq); }}
                      className={e.seq === highlightSeq || e.seq === selectedSeq ? "row-highlight" : undefined}
                      initial={{ opacity: 0, y: -4 }}
                      animate={{ opacity: 1, y: 0 }}
                      exit={{ opacity: 0 }}
                      transition={{ duration: 0.18, ease: EASE_OUT }}
                      onClick={() => setSelectedSeq(selectedSeq === e.seq ? null : e.seq)}
                      style={{ cursor: "pointer" }}
                    >
                      <td className="tabular muted-text">{clock(e.timestampMs)}</td>
                      <td className="tabular muted-text">#{e.seq}</td>
                      <td><span className={`method-tag method-tag--${e.method}`}>{e.method}</span></td>
                      <td className="mono-cell">{e.target}</td>
                      <td><span className={`status-badge ${statusClass(e.status)}`}>{e.status}</span></td>
                      <td className="tabular num-col">{e.requestBodyBytes ? fmtBytes(e.requestBodyBytes) : "—"}</td>
                      <td className="tabular num-col">{fmtBytes(e.responseBytes)}</td>
                      <td className="tabular muted-text num-col">{e.durationUs != null ? `${(e.durationUs / 1000).toFixed(2)} ms` : "—"}</td>
                    </motion.tr>
                  ))}
                </AnimatePresence>
              )}
            </tbody>
          </table>
        </div>
      </motion.section>
    </motion.div>
  );
}

const ROUTE_DETAILS = {
  "/health": {
    behavior: "200 {\"status\":\"ok\"} for GET/HEAD. The dashboard probes this to decide LIVE vs DEMO.",
    curl: "curl http://127.0.0.1:8080/health",
    sample: "HTTP/1.1 200 OK · {\"status\":\"ok\"}",
  },
  "/api/status": {
    behavior: "200 JSON telemetry: server info (pid, workers, uptime), Win32 process counters (CPU time, working set, threads, handles) and lifetime request metrics by route and status.",
    curl: "curl http://127.0.0.1:8080/api/status",
    sample: "HTTP/1.1 200 OK · application/json (see Overview for the live values)",
  },
  "/api/events": {
    behavior: "200 JSON array of the last 120 handled requests, newest first: seq, timestamp, method, target, status, byte counts, and durationUs.",
    curl: "curl http://127.0.0.1:8080/api/events",
    sample: "HTTP/1.1 200 OK · {\"status\":\"ok\",\"events\":[{seq,method,target,status,durationUs,…}]}",
  },
  "/api/connections": {
    behavior: "200 JSON list of active keep-alive TCP sockets currently associated with the IOCP completion port, including remote endpoint, ageMs, requestsServed, bytesIn and bytesOut.",
    curl: "curl http://127.0.0.1:8080/api/connections",
    sample: "HTTP/1.1 200 OK · {\"status\":\"ok\",\"connections\":[{remoteEndpoint,ageMs,requestsServed,bytesIn,bytesOut}]}",
  },
  "/echo": {
    behavior: "POST only. Echoes the request body verbatim as application/octet-stream (max 1 MiB). Other methods on this path return 405.",
    curl: "curl -X POST -d 'hello iocp' http://127.0.0.1:8080/echo",
    sample: "HTTP/1.1 200 OK · hello iocp",
  },
  "/": {
    behavior: "Serves this console. Registered only when the frontend bundle exists next to the executable; otherwise 404 (API-only mode).",
    curl: "curl http://127.0.0.1:8080/",
    sample: "HTTP/1.1 200 OK · text/html",
  },
};

export function RoutesView({ status, browserTests, onTest, onOpenCustom }) {
  const m = status?.metrics;
  const [openPath, setOpenPath] = useState(null);
  const [copiedPath, setCopiedPath] = useState(null);

  function copyCurl(path, cmd) {
    navigator.clipboard?.writeText(cmd);
    setCopiedPath(path);
    setTimeout(() => setCopiedPath((prev) => (prev === path ? null : prev)), 1500);
  }

  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead title="Routes" sub="Handlers registered on the IOCP server, with live server-side hit counts.">
        <button className="primary-btn" type="button" onClick={onOpenCustom}>Test a route</button>
      </ViewHead>
      <motion.section className="panel panel--flush" variants={rise} aria-label="Routes table">
        <div className="table-wrap">
          <table className="data-table">
            <thead>
              <tr><th>Route</th><th className="num-col">Server hits</th><th>Share</th><th>Content-Type</th><th>Last test</th><th /></tr>
            </thead>
            <tbody>
              {ROUTES.map((r) => {
                const hits = m?.requestsByRoute?.[r.path] || 0;
                const share = m?.requests ? (hits / m.requests) * 100 : 0;
                const test = browserTests[r.path];
                const detail = ROUTE_DETAILS[r.path];
                const expanded = openPath === r.path;
                return (
                  <Fragment key={r.path}>
                  <tr>
                    <td>
                      <span className="route-cell">
                        <span className={`method-tag method-tag--${r.method}`}>{r.method}</span>
                        <button
                          type="button"
                          className="route-expand-btn"
                          aria-expanded={expanded}
                          onClick={() => setOpenPath(expanded ? null : r.path)}
                        >
                          {r.path} <span aria-hidden="true">{expanded ? "▾" : "▸"}</span>
                        </button>
                      </span>
                      <div className="muted-text route-desc">{r.desc}</div>
                    </td>
                    <td className="tabular num-col"><strong>{num(hits)}</strong></td>
                    <td>
                      <span className="share-cell">
                        <span className="share-track">
                          <motion.span className="share-fill" animate={{ width: `${share}%` }} transition={{ type: "spring", stiffness: 120, damping: 26 }} />
                        </span>
                        <span className="tabular muted-text">{share.toFixed(1)}%</span>
                      </span>
                    </td>
                    <td className="tabular muted-text">{r.contentType}</td>
                    <td className="tabular">
                      {test ? (
                        <>
                          <span className={`status-badge ${statusClass(test.lastStatus)}`}>{test.lastStatus || "ERR"}</span>
                          {" "}{test.avgMs.toFixed(1)} ms avg · {test.hits}× here
                        </>
                      ) : "—"}
                    </td>
                    <td>
                      <motion.button
                        className="ghost-btn ghost-btn--sm"
                        type="button"
                        whileTap={{ scale: 0.95 }}
                        onClick={() => onTest(r.method, r.path, r.method === "POST" ? '{"hello":"iocp"}' : null)}
                      >
                        Test →
                      </motion.button>
                    </td>
                  </tr>
                  <AnimatePresence initial={false}>
                    {expanded && (
                      <tr className="route-detail-row">
                        <td colSpan="6">
                          <motion.div
                            className="route-detail"
                            initial={{ opacity: 0, height: 0 }}
                            animate={{ opacity: 1, height: "auto" }}
                            exit={{ opacity: 0, height: 0 }}
                            transition={{ duration: 0.22, ease: EASE_OUT }}
                            style={{ overflow: "hidden" }}
                          >
                            <p>{detail.behavior}</p>
                            <div className="route-detail__grid">
                              <div>
                                <h4>
                                  Example request{" "}
                                  <button
                                    type="button"
                                    className="ghost-btn ghost-btn--sm"
                                    onClick={() => copyCurl(r.path, detail.curl)}
                                  >
                                    {copiedPath === r.path ? "Copied" : "Copy"}
                                  </button>
                                </h4>
                                <pre className="route-detail__code">{detail.curl}</pre>
                              </div>
                              <div>
                                <h4>Expected response</h4>
                                <pre className="route-detail__code">{detail.sample}</pre>
                              </div>
                              <div>
                                <h4>Availability</h4>
                                <p className="tabular">
                                  {hits > 0 ? `Receiving traffic: ${num(hits)} hits this process run` : "No hits yet this process run"}
                                  {test ? ` · last tested here: ${test.lastStatus} in ${test.avgMs.toFixed(1)} ms` : ""}
                                </p>
                              </div>
                            </div>
                          </motion.div>
                        </td>
                      </tr>
                    )}
                  </AnimatePresence>
                  </Fragment>
                );
              })}
            </tbody>
          </table>
        </div>
      </motion.section>
      <motion.p className="view-sub" variants={rise}>
        Unknown paths return 404; unsupported methods on known paths return 405. HEAD falls back to GET. Try both in the tester.
      </motion.p>
    </motion.div>
  );
}

function pct(sorted, p) {
  if (!sorted.length) return 0;
  return sorted[Math.min(sorted.length - 1, Math.max(0, Math.ceil((p / 100) * sorted.length) - 1))];
}

export function BenchmarkView({ mode, execute, pollNow, announce }) {
  const [endpoint, setEndpoint] = useState("GET /health");
  const [concurrency, setConcurrency] = useState(10);
  const [total, setTotal] = useState(100);
  const [payload, setPayload] = useState('{"benchmark":"iocp-burst"}');
  const [running, setRunning] = useState(false);
  const [progress, setProgress] = useState(0);
  const [elapsed, setElapsed] = useState(0);
  const [stats, setStats] = useState({ rps: 0, p50: 0, p95: 0, p99: 0, err: 0 });
  const [samples, setSamples] = useState([]);
  const [stateLabel, setStateLabel] = useState("idle");
  const abortRef = useRef(false);
  const timerRef = useRef(null);

  useEffect(() => () => { if (timerRef.current) clearInterval(timerRef.current); }, []);

  async function run() {
    if (running) return;
    abortRef.current = false;
    setRunning(true);
    setProgress(0);
    setElapsed(0);
    setSamples([]);
    setStats({ rps: 0, p50: 0, p95: 0, p99: 0, err: 0 });
    setStateLabel(`running · ${mode}`);
    const [method, path] = endpoint.split(" ");
    const body = method === "POST" ? payload : null;
    const latencies = [];
    let errors = 0;
    const start = performance.now();
    timerRef.current = setInterval(() => setElapsed((performance.now() - start) / 1000), 100);
    let claimed = 0;

    const worker = async () => {
      while (!abortRef.current) {
        const idx = claimed++;
        if (idx >= total) return;
        const res = await execute(method, path, body, false);
        latencies.push(res.duration);
        if (!res.ok) errors += 1;
        const done = latencies.length;
        setProgress(Math.min(100, (done / total) * 100));
        if (done % 4 === 0 || done === total) {
          const el = Math.max(0.01, (performance.now() - start) / 1000);
          const sorted = [...latencies].sort((a, b) => a - b);
          setStats({
            rps: Math.round(done / el),
            p50: pct(sorted, 50), p95: pct(sorted, 95), p99: pct(sorted, 99),
            err: (errors / done) * 100,
          });
          setSamples(latencies.slice(-80));
        }
      }
    };
    await Promise.all(Array.from({ length: Math.min(concurrency, total) }, () => worker()));
    if (timerRef.current) clearInterval(timerRef.current);
    setRunning(false);
    const finalLabel = abortRef.current ? "stopped" : "completed";
    const finalElapsed = Math.max(0.01, (performance.now() - start) / 1000);
    const finalRps = Math.round(latencies.length / finalElapsed);
    setStateLabel(finalLabel);
    announce?.(abortRef.current ? "Load test stopped." : `Load test completed. ${finalRps} requests per second.`);
    await pollNow(true);
  }

  const isPost = endpoint.startsWith("POST");

  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead title="Load test" sub="Browser-originated burst against this server. Watch the worker modules and log printer react while it runs." />
      <div className="bench-layout">
        <motion.section className="panel bench-controls" variants={rise} aria-label="Benchmark configuration">
          <div className="panel-head">
            <div>
              <h2>Configuration</h2>
              <p className="panel-sub">{mode === "live" ? "Requests go to the live backend" : mode === "demo" ? "Simulated results · no server involved" : "Waiting for backend mode"}</p>
            </div>
          </div>
          <div className="form-group">
            <label htmlFor="bench-endpoint">Target</label>
            <select id="bench-endpoint" className="control-input" value={endpoint} onChange={(e) => setEndpoint(e.target.value)}>
              <option value="GET /health">GET /health</option>
              <option value="GET /api/status">GET /api/status</option>
              <option value="GET /api/events">GET /api/events</option>
              <option value="POST /echo">POST /echo</option>
            </select>
          </div>
          <div className="form-group">
            <label>Concurrency: <strong className="tabular">{concurrency}</strong></label>
            <input type="range" min="1" max="50" value={concurrency} onChange={(e) => setConcurrency(Number(e.target.value))} className="control-range" aria-label="Concurrent requests" />
            <div className="range-ticks tabular"><span>1</span><span>50</span></div>
          </div>
          <div className="form-group">
            <label>Total requests: <strong className="tabular">{total}</strong></label>
            <div className="filter-pills">
              {[50, 100, 250, 500, 1000].map((n) => (
                <button key={n} type="button" className={`filter-pill${total === n ? " is-active" : ""}`} aria-pressed={total === n} onClick={() => setTotal(n)}>{n}</button>
              ))}
            </div>
          </div>
          <p className="panel-sub" style={{ marginTop: "-4px", fontSize: "0.78rem", lineHeight: 1.4 }}>
            Idle browser tabs normally keep only 3–6 sockets open. Use <strong>Run burst</strong> above for live demand, or run <code>python tests/benchmark_suite.py</code> locally for 64+ raw TCP connections.
          </p>
          <AnimatePresence initial={false}>
            {isPost && (
              <motion.div
                className="form-group"
                initial={{ opacity: 0, height: 0 }}
                animate={{ opacity: 1, height: "auto" }}
                exit={{ opacity: 0, height: 0 }}
                transition={{ duration: 0.2, ease: EASE_OUT }}
                style={{ overflow: "hidden" }}
              >
                <label htmlFor="bench-payload">POST /echo payload</label>
                <input id="bench-payload" type="text" className="control-input" value={payload} onChange={(e) => setPayload(e.target.value)} />
              </motion.div>
            )}
          </AnimatePresence>
          <div className="bench-actions">
            <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} disabled={running} onClick={run}>
              {running ? "Running…" : "Run burst"}
            </motion.button>
            <button className="ghost-btn" type="button" disabled={!running} onClick={() => { abortRef.current = true; }}>
              Stop
            </button>
          </div>
          <div className="progress-wrap">
            <div className="progress-track" role="progressbar" aria-valuenow={Math.round(progress)} aria-valuemin="0" aria-valuemax="100" aria-label="Benchmark progress">
              <motion.div className="progress-fill" animate={{ width: `${progress}%` }} transition={{ duration: 0.15 }} />
            </div>
            <span className="progress-label tabular">
              {running ? `${Math.round((progress / 100) * total)} / ${total} · ${elapsed.toFixed(1)}s` : `Ready · 0 / ${total}`}
            </span>
          </div>
        </motion.section>

        <div className="bench-results">
          {/* Reference-inspired Indigo Light Bento Hero Row */}
          <motion.div className="bench-hero-row" variants={rise}>
            <div className="bento-card bench-hero-white">
              <span className="kpi-card__label">Live Throughput</span>
              <strong className="bench-hero-big tabular">{num(stats.rps)} <small>req/s</small></strong>
              <div className="bench-hero-foot">
                <span className="delta-pill delta-pill--good tabular">{stats.err.toFixed(1)}% err</span>
                <span className="panel-tag tabular">{endpoint}</span>
              </div>
            </div>

            <div className="bento-card bench-hero-navy">
              <span className="bench-hero-navy__label">p95 Latency Spotlight</span>
              <strong className="bench-hero-navy__val tabular">{stats.p95.toFixed(1)}<small> ms</small></strong>
              <div className="bench-hero-foot">
                <span className="bench-hero-navy__pill tabular">p50 {stats.p50.toFixed(1)} ms</span>
                <span className="bench-hero-navy__pill tabular">p99 {stats.p99.toFixed(1)} ms</span>
              </div>
            </div>

            <div className="bento-card bench-hero-bars">
              <div className="panel-head">
                <div>
                  <span className="kpi-card__label">Recent Pulse</span>
                  <div className="bench-pulse-sub tabular">{samples.length} samples</div>
                </div>
                <span className="panel-tag tabular">{stateLabel}</span>
              </div>
              <div className="bench-mini-bars" aria-hidden="true">
                {(() => {
                  const recent = samples.slice(-12);
                  const max = Math.max(1, ...recent);
                  const peakIdx = recent.length ? recent.indexOf(Math.max(...recent)) : -1;
                  return (recent.length ? recent : Array(12).fill(0)).map((v, i) => (
                    <span
                      key={i}
                      className={`bench-mini-bar${i === peakIdx && v > 0 ? " is-peak" : ""}`}
                      style={{ height: `${recent.length ? Math.max(16, (v / max) * 100) : 20}%` }}
                    />
                  ));
                })()}
              </div>
            </div>
          </motion.div>

          <motion.section className="panel" variants={rise} aria-label="Benchmark latency samples">
            <div className="panel-head">
              <div>
                <h2>Burst latency samples</h2>
                <p className="panel-sub">Round-trip time measured by this browser (last 80 shown)</p>
              </div>
              <span className="panel-tag tabular">
                {mode === "demo" ? "simulated · " : ""}{stateLabel}
              </span>
            </div>
            <div className="chart-well">
              <div className="chart-wrap chart-wrap--short">
                <BenchChart samples={samples} />
              </div>
            </div>
          </motion.section>
        </div>
      </div>
    </motion.div>
  );
}

export const ARCH_STAGES = {
  client: { title: "01 · TCP client & connection", file: "src/connection.cpp", badge: "Transport", desc: "A browser, curl or load tester opens a TCP socket. HTTP/1.1 keep-alive lets it carry many requests; each connection owns receive/send byte buffers and an overlapped state machine.", specs: ["Keep-alive sockets", "Per-connection buffers", "Graceful close"] },
  acceptex: { title: "02 · AcceptEx pool", file: "src/server.cpp · post_accept()", badge: "WinSock2", desc: "The server pre-posts overlapped AcceptEx operations on pooled sockets, so accepting a connection never blocks a thread. Completed accepts are handed straight to the IOCP.", specs: ["Overlapped AcceptEx", "Pre-allocated sockets", "SO_UPDATE_ACCEPT_CONTEXT"] },
  iocp: { title: "03 · IOCP completion queue", file: "src/io_context.cpp", badge: "Kernel queue", desc: "CreateIoCompletionPort associates sockets with one completion port. A pool of worker threads (one per logical core by default) dequeues finished I/O with GetQueuedCompletionStatus and dispatches it.", specs: ["CreateIoCompletionPort", "Worker thread pool", "OVERLAPPED per operation"] },
  parser: { title: "04 · HttpParser", file: "src/http_parser.cpp", badge: "Parser", desc: "An incremental state machine over the byte stream: request line, headers, then Content-Length or chunked body. Fragmented and pipelined requests parse correctly; oversized or malformed input is rejected with 400/413/431.", specs: ["Incremental parse", "Chunked + Content-Length", "Bounded buffers"] },
  router: { title: "05 · Router", file: "src/router.cpp", badge: "Dispatch", desc: "Exact-match dispatch on method + path (query strings stripped). HEAD falls back to GET handlers. Unmatched paths return 404, known paths with the wrong method return 405 with Allow. Every handled request is counted here — that is what the log showed you.", specs: ["GET · HEAD · POST", "404 / 405 guards", "Per-route counters"] },
  wsasend: { title: "06 · WSASend flush", file: "src/connection.cpp", badge: "Egress", desc: "The handler's response is serialized (status line, headers, body) into an overlapped WSASend. Partial sends are handled, then the socket recycles for the next keep-alive request — or closes if the client asked.", specs: ["Overlapped WSASend", "Partial-send handling", "Keep-alive recycle"] },
};
const STAGE_ORDER = ["client", "acceptex", "iocp", "parser", "router", "wsasend"];

const SIM_SAMPLES = [
  { label: "GET /health", method: "GET", path: "/health", body: null },
  { label: "POST /echo", method: "POST", path: "/echo", body: '{"sim":true}' },
  { label: "GET /missing (404)", method: "GET", path: "/missing", body: null },
];
const SIM_STEPS = [
  ["Request received", "Bytes arrive on the socket; the incremental HttpParser frames the request line, headers and body."],
  ["Connection handled", "AcceptEx completes on a pre-posted socket; the connection is associated with the IOCP and gets its buffers."],
  ["Async I/O posted", "WSARecv is posted overlapped — no thread blocks waiting for the network."],
  ["Completion arrives", "The kernel dequeues a completion packet from the IOCP with GetQueuedCompletionStatus."],
  ["Worker processes", "A pooled worker thread runs the parser and the router handler for this request."],
  ["Response returned", "The handler's response is flushed with overlapped WSASend; the socket recycles for keep-alive."],
];

// Step-by-step playback of one real request through the pipeline. The final
// stage executes against the actual backend (or the labelled simulator).
function LifecycleSimulator({ execute, pollNow, findEvent, workerCount, onViewInFeed, announce }) {
  const [sampleIdx, setSampleIdx] = useState(0);
  const [step, setStep] = useState(-1); // -1 idle, 0..5 stages
  const [result, setResult] = useState(null);
  const [playing, setPlaying] = useState(false);
  const timerRef = useRef(null);
  const sample = SIM_SAMPLES[sampleIdx];

  useEffect(() => () => { if (timerRef.current) clearInterval(timerRef.current); }, []);

  async function finishExecution() {
    const res = await execute(sample.method, sample.path, sample.body, true);
    await pollNow(true);
    const ev = findEvent ? (await new Promise((r) => setTimeout(() => r(findEvent(sample.path, res.status)), 80))) : null;
    setResult({ ...res, seq: ev?.seq ?? null, serverMs: ev?.durationUs != null ? ev.durationUs / 1000 : null });
    announce?.(`Lifecycle complete: ${sample.method} ${sample.path} returned ${res.status}.`);
  }

  function playAuto() {
    if (playing) return;
    setResult(null);
    setStep(0);
    setPlaying(true);
    let i = 0;
    timerRef.current = setInterval(async () => {
      i += 1;
      if (i > 5) {
        clearInterval(timerRef.current);
        setPlaying(false);
        await finishExecution();
      } else {
        setStep(i);
      }
    }, 450);
  }

  function stepOnce() {
    if (playing) return;
    if (step >= 5) { if (!result) finishExecution(); return; }
    if (step === -1) setResult(null);
    setStep(step + 1);
  }

  function reset() {
    if (timerRef.current) clearInterval(timerRef.current);
    setPlaying(false);
    setStep(-1);
    setResult(null);
  }

  const workers = Math.max(1, workerCount || 12);

  return (
    <motion.section className="panel sim-panel tour-target" variants={rise} aria-label="Request lifecycle simulator">
      <div className="panel-head">
        <div>
          <h2>Request lifecycle simulator</h2>
          <p className="panel-sub">
            Play one real request through the pipe, stage by stage. Stages 1–5 are the
            server's actual path; the final step executes against the backend you are connected to.
          </p>
        </div>
        <div className="panel-head__actions">
          <label className="check-label">
            Sample
            <select
              className="control-input sim-select"
              value={sampleIdx}
              aria-label="Sample request"
              onChange={(e) => { reset(); setSampleIdx(Number(e.target.value)); }}
            >
              {SIM_SAMPLES.map((s, i) => <option key={s.label} value={i}>{s.label}</option>)}
            </select>
          </label>
          <button className="ghost-btn ghost-btn--sm" type="button" onClick={stepOnce} disabled={playing}>
            Step ›
          </button>
          <motion.button className="primary-btn" type="button" whileTap={{ scale: 0.97 }} onClick={playAuto} disabled={playing}>
            {playing ? "Playing…" : "Run request"}
          </motion.button>
          <button className="ghost-btn ghost-btn--sm" type="button" onClick={reset}>Reset</button>
        </div>
      </div>

      <div className="sim-steps" role="list" aria-label="Lifecycle stages">
        {SIM_STEPS.map(([title, desc], i) => {
          const state = result && i === 5 ? "done" : i < step ? "done" : i === step ? "active" : "pending";
          return (
            <motion.div
              key={title}
              className={`sim-step sim-step--${state}`}
              role="listitem"
              aria-current={state === "active" ? "step" : undefined}
              animate={{ scale: state === "active" ? 1.01 : 1 }}
              transition={{ type: "spring", stiffness: 300, damping: 24 }}
            >
              <span className="sim-step__led" aria-hidden="true" />
              <div className="sim-step__body">
                <strong>{i + 1}. {title}</strong>
                <p>{desc}</p>
              </div>
            </motion.div>
          );
        })}
      </div>

      <AnimatePresence>
        {result && (
          <motion.div
            className="sim-result tabular"
            aria-live="polite"
            initial={{ opacity: 0, y: 8 }}
            animate={{ opacity: 1, y: 0 }}
            exit={{ opacity: 0, y: -6 }}
            transition={{ duration: 0.22, ease: EASE_OUT }}
          >
            <span><em>METHOD</em><strong>{sample.method}</strong></span>
            <span><em>PATH</em><strong>{sample.path}</strong></span>
            <span><em>STATUS</em><strong>{result.status || "ERR"}</strong></span>
            <span><em>SEQ</em><strong>{result.seq != null ? `#${result.seq}` : "—"}</strong></span>
            <span><em>TIME</em><strong>{result.duration.toFixed(2)} ms</strong></span>
            {result.serverMs != null && <span><em>SERVER HANDLER</em><strong>{result.serverMs.toFixed(2)} ms</strong></span>}
            <span><em>RESPONSE</em><strong>{result.size} B</strong></span>
            <span><em>WORKER</em><strong>{result.seq != null ? `W${String((result.seq % workers) + 1).padStart(2, "0")}*` : "—"}</strong></span>
            {result.seq != null && (
              <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onViewInFeed?.(result.seq)}>
                View #{result.seq} in log →
              </button>
            )}
            <span className="sim-result__note">*Worker mapping is illustrative (seq mod workers), not server-reported.</span>
          </motion.div>
        )}
      </AnimatePresence>
    </motion.section>
  );
}

export function ArchitectureView({ execute, pollNow, onViewInFeed, announce, findEvent, workerCount }) {
  const [stage, setStage] = useState("client");
  const [traced, setTraced] = useState(null);
  const [traceMsg, setTraceMsg] = useState("Idle — run a trace or pick a stage.");
  const [tracing, setTracing] = useState(false);
  const info = ARCH_STAGES[stage];

  async function trace() {
    if (tracing) return;
    setTracing(true);
    for (const key of STAGE_ORDER) {
      setStage(key);
      setTraced(key);
      setTraceMsg(`Stage ${ARCH_STAGES[key].title.split(" ")[0]} — ${ARCH_STAGES[key].title.split("· ")[1]}…`);
      await new Promise((r) => setTimeout(r, 280));
      setTraced(null);
    }
    const res = await execute("GET", "/health", null, true);
    await pollNow(true);
    setTraceMsg(`Sent a real GET /health → ${res.status} in ${res.duration.toFixed(2)} ms. Staged delays above are illustrative; the request itself is instant.`);
    announce?.(`Trace complete. GET /health returned ${res.status}.`);
    setTracing(false);
  }

  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead title="System map" sub="One request's path through the Windows IOCP pipeline — follow the signal. Select a stage to see the code behind it.">
        <button className="ghost-btn" type="button" disabled={tracing} onClick={trace}>
          {tracing ? "Tracing…" : "Trace a request"}
        </button>
      </ViewHead>

      <motion.section className="panel" variants={rise} aria-label="Request pipeline">
        <div className="pipeline">
          {STAGE_ORDER.map((key, i) => {
            const st = ARCH_STAGES[key];
            const label = st.title.split("· ")[1];
            const sub = st.title.split("· ")[0];
            return (
              <span key={key} className="pipeline-step">
                {i > 0 && <span className="pipeline-link" aria-hidden="true">→</span>}
                <motion.button
                  type="button"
                  className={`pipeline-node${stage === key ? " is-selected" : ""}${traced === key ? " is-traced" : ""}`}
                  whileHover={{ y: -2 }}
                  whileTap={{ scale: 0.97 }}
                  transition={{ type: "spring", stiffness: 320, damping: 24 }}
                  onClick={() => setStage(key)}
                >
                  <span className="pipeline-node__step">{sub}</span>
                  <strong>{label}</strong>
                  <small>{st.badge}</small>
                </motion.button>
              </span>
            );
          })}
        </div>
        <p className="panel-sub tabular">{traceMsg}</p>
      </motion.section>

      <LifecycleSimulator
        execute={execute}
        pollNow={pollNow}
        findEvent={findEvent}
        workerCount={workerCount}
        onViewInFeed={onViewInFeed}
        announce={announce}
      />

      <div className="grid-main grid-main--lower">
        <motion.section className="panel" variants={rise} aria-label="Stage detail">
          <AnimatePresence mode="wait">
            <motion.div
              key={stage}
              initial={{ opacity: 0, y: 6 }}
              animate={{ opacity: 1, y: 0 }}
              exit={{ opacity: 0, y: -6 }}
              transition={{ duration: 0.2, ease: EASE_OUT }}
            >
              <div className="panel-head">
                <div>
                  <h2>{info.title}</h2>
                  <p className="panel-sub mono">{info.file}</p>
                </div>
                <span className="panel-tag">{info.badge}</span>
              </div>
              <p className="stage-desc">{info.desc}</p>
              <div className="stage-specs">
                {info.specs.map((spec) => <span key={spec} className="spec-chip">{spec}</span>)}
              </div>
            </motion.div>
          </AnimatePresence>
        </motion.section>

        <motion.section className="panel" variants={rise} aria-label="Build profile">
          <div className="panel-head"><div><h2>Build profile</h2></div></div>
          <dl className="spec-list tabular">
            <div><dt>Language</dt><dd>C++20 · zero dependencies</dd></div>
            <div><dt>I/O model</dt><dd>Windows IOCP</dd></div>
            <div><dt>Primitives</dt><dd>AcceptEx · WSARecv · WSASend</dd></div>
            <div><dt>HTTP</dt><dd>1.1 · keep-alive · chunked</dd></div>
            <div><dt>Limits</dt><dd>16 KiB headers · 1 MiB body</dd></div>
            <div><dt>Telemetry</dt><dd>Win32 process counters</dd></div>
          </dl>
        </motion.section>
      </div>
    </motion.div>
  );
}

import { TrafficChart } from "./charts.jsx";

// §8: performance analysis from live counters only. Benchmark latency lives
// in Load test; everything here is server-reported or derived from it.
export function PerformanceView({ status, history, mode }) {
  const [windowSize, setWindowSize] = useState(90);
  const m = status?.metrics;
  const sliced = history.slice(-windowSize);
  const finite = (key) => sliced.map((h) => h[key]).filter(Number.isFinite);
  const peak = (key) => (finite(key).length ? Math.max(...finite(key)) : 0);
  const avg = (key) => (finite(key).length ? finite(key).reduce((a, b) => a + b, 0) / finite(key).length : 0);
  const statusEntries = Object.entries(m?.responsesByStatus || {}).sort((a, b) => Number(a[0]) - Number(b[0]));
  const statusTotal = statusEntries.reduce((sum, [, c]) => sum + c, 0) || 1;

  const peakRps = Math.round(peak("rps"));
  const avgKbps = (avg("bps") / 1024).toFixed(1);
  const peakConn = Math.round(peak("conn"));
  const errInWin = Math.round(avg("eps") * Math.max(1, sliced.length));
  const okCount = statusEntries.filter(([c]) => Number(c) >= 200 && Number(c) < 300).reduce((s, [, n]) => s + n, 0);
  const err4xxCount = statusEntries.filter(([c]) => Number(c) >= 400 && Number(c) < 500).reduce((s, [, n]) => s + n, 0);
  const err5xxCount = statusEntries.filter(([c]) => Number(c) >= 500).reduce((s, [, n]) => s + n, 0);
  const okPct = Math.round((okCount / statusTotal) * 100);
  const e4Pct = Math.round((err4xxCount / statusTotal) * 100);
  const e5Pct = Math.round((err5xxCount / statusTotal) * 100);

  const cpuSamples = sliced.slice(-8).map((h) => (Number.isFinite(h.cpu) ? h.cpu : 0));
  const cpuMax = Math.max(1, ...cpuSamples);
  const cpuPeakIdx = cpuSamples.length ? cpuSamples.indexOf(Math.max(...cpuSamples)) : -1;

  return (
    <motion.div className="view-stack" variants={container} initial="hidden" animate="show">
      <ViewHead
        title="Performance"
        sub={mode === "live"
          ? "Server-reported counters and rates derived between polls. Latency percentiles come from the Load test view (browser-measured)."
          : "Simulated performance data. Start http_server.exe locally for measured counters — nothing here is fabricated benchmark evidence."}
      >
        <label className="check-label">
          Window
          <select className="control-input sim-select" value={windowSize} onChange={(e) => setWindowSize(Number(e.target.value))} aria-label="Chart window in samples">
            <option value={30}>Last 30 polls</option>
            <option value={60}>Last 60 polls</option>
            <option value={90}>Last 90 polls</option>
          </select>
        </label>
      </ViewHead>

      {/* Reference-inspired Sage/Lime/Mist Bento Hero Row */}
      <motion.div className="perf-hero-row" variants={rise}>
        <div className="bento-card perf-mist-card">
          <div className="panel-head">
            <span className="kpi-card__label">Peak Throughput</span>
            <span className="perf-lime-pill tabular">{mode === "live" ? "Live" : "Simulated"}</span>
          </div>
          <strong className="perf-hero-big tabular">{num(peakRps)} <small>req/s</small></strong>
          <div className="perf-hero-meta tabular">
            <span>Avg: <strong>{avgKbps} KB/s</strong></span>
            <span>Errors: <strong>{errInWin}</strong></span>
          </div>
        </div>

        <div className="bento-card perf-activity-card">
          <div className="panel-head">
            <div>
              <span className="kpi-card__label">CPU Activity</span>
              <div className="perf-activity-val tabular">
                {cpuSamples.length ? `${cpuSamples[cpuSamples.length - 1].toFixed(1)}%` : "0.0%"}
              </div>
            </div>
            <span className="panel-tag tabular">last {cpuSamples.length || 0}</span>
          </div>
          <div className="perf-lime-bars" aria-hidden="true">
            {(cpuSamples.length ? cpuSamples : Array(8).fill(0)).map((v, i) => {
              const isPeak = i === cpuPeakIdx && v > 0;
              return (
                <div key={i} className="perf-lime-col">
                  {isPeak && <span className="perf-lime-tip tabular">{v.toFixed(1)}%</span>}
                  <span
                    className={`perf-lime-bar${isPeak ? " is-lime" : ""}`}
                    style={{ height: `${cpuSamples.length ? Math.max(18, (v / cpuMax) * 100) : 22}%` }}
                  />
                </div>
              );
            })}
          </div>
        </div>

        <div className="bento-card perf-sage-card">
          <div className="panel-head">
            <span className="kpi-card__label" style={{ color: "#1E3A2F" }}>Peak Connections</span>
            <span className="perf-sage-chip tabular">IOCP</span>
          </div>
          <strong className="perf-sage-big tabular">{num(peakConn)}</strong>
          <div className="perf-hero-meta tabular" style={{ color: "#2D4F41" }}>
            <span>Open now: <strong>{num(status?.activeConnections ?? 0)}</strong></span>
            <span>Window: <strong>{sliced.length}</strong></span>
          </div>
        </div>
      </motion.div>

      <div className="perf-grid">
        <motion.section className="panel" variants={rise} aria-label="Connections over time">
          <div className="panel-head"><div><h2>Active connections</h2><p className="panel-sub">Open IOCP sockets per poll</p></div></div>
          <div className="chart-well"><TrafficChart history={sliced} metric="conn" /></div>
        </motion.section>
        <motion.section className="panel" variants={rise} aria-label="CPU usage over time">
          <div className="panel-head"><div><h2>Process CPU</h2><p className="panel-sub">Share of all cores, from Win32 process times</p></div></div>
          <div className="chart-well"><TrafficChart history={sliced} metric="cpu" /></div>
        </motion.section>
        <motion.section className="panel" variants={rise} aria-label="Throughput over time">
          <div className="panel-head"><div><h2>Response throughput</h2><p className="panel-sub">Generated response bytes per second</p></div></div>
          <div className="chart-well"><TrafficChart history={sliced} metric="bps" /></div>
        </motion.section>
        <motion.section className="panel" variants={rise} aria-label="Request bytes in over time">
          <div className="panel-head"><div><h2>Bytes in</h2><p className="panel-sub">Request body bytes per second, derived between polls</p></div></div>
          <div className="chart-well"><TrafficChart history={sliced} metric="bin" /></div>
        </motion.section>
        <motion.section className="panel perf-span-2" variants={rise} aria-label="Status distribution">
          <div className="panel-head"><div><h2>Response Mix</h2><p className="panel-sub">Lifetime responses by status class (server counters)</p></div></div>
          <div className="perf-mix-layout">
            <div className="perf-bubbles" aria-hidden="true">
              <div className="perf-bubble perf-bubble--lg tabular"><strong>{okPct}%</strong><span>2xx</span></div>
              <div className="perf-bubble perf-bubble--md tabular"><strong>{e4Pct}%</strong><span>4xx</span></div>
              <div className="perf-bubble perf-bubble--sm tabular"><strong>{e5Pct}%</strong><span>5xx</span></div>
            </div>
            <div className="route-bars" style={{ flex: 1 }}>
              {statusEntries.length ? (
                <AnimatePresence initial={false}>
                  {statusEntries.map(([code, count]) => (
                    <motion.div
                      key={code}
                      initial={{ opacity: 0, y: 6 }}
                      animate={{ opacity: 1, y: 0 }}
                      exit={{ opacity: 0 }}
                      transition={{ duration: 0.2, ease: EASE_OUT }}
                    >
                      <div className="route-bar__row">
                        <span className={`status-badge ${statusClass(Number(code))}`}>{code}</span>
                        <span className="tabular">{num(count)} · {((count / statusTotal) * 100).toFixed(1)}%</span>
                      </div>
                      <div className="route-bar__track">
                        <motion.div
                          className={`route-bar__fill route-bar__fill--${Number(code) >= 500 ? "err" : Number(code) >= 400 ? "warn" : "ok"}`}
                          animate={{ width: `${(count / statusTotal) * 100}%` }}
                          transition={{ type: "spring", stiffness: 120, damping: 26 }}
                        />
                      </div>
                    </motion.div>
                  ))}
                </AnimatePresence>
              ) : <span className="muted-text">Waiting for telemetry…</span>}
            </div>
          </div>
        </motion.section>

        {(status?.executor || status?.iocp || status?.metrics?.latencyUs) && (
          <motion.section className="panel perf-span-2" variants={rise} aria-label="Executor and IOCP telemetry">
            <div className="panel-head">
              <div>
                <h2>Executor &amp; IOCP telemetry</h2>
                <p className="panel-sub">Bounded application task pool, socket I/O counters, and server-side handler latency</p>
              </div>
              <span className="panel-tag tabular">{mode === "live" ? "live" : "simulated"}</span>
            </div>
            <div style={{ display: "grid", gridTemplateColumns: "repeat(auto-fit, minmax(170px, 1fr))", gap: "12px", marginTop: "12px" }}>
              {status?.executor && (
                <>
                  <div className="bento-card" style={{ padding: "12px 14px" }}>
                    <span className="kpi-card__label">Task Queue</span>
                    <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                      {num(status.executor.queueSize)} / {num(status.executor.queueCapacity)}
                    </div>
                    <small className="muted-text tabular">Active workers: {num(status.executor.activeWorkers)} / {num(status.executor.workerCount)}</small>
                  </div>
                  <div className="bento-card" style={{ padding: "12px 14px" }}>
                    <span className="kpi-card__label">Tasks Completed</span>
                    <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                      {num(status.executor.completedTasks)}
                    </div>
                    <small className="muted-text tabular">Rejected: {num(status.executor.rejectedTasks)} · Canceled: {num(status.executor.canceledTasks)}</small>
                  </div>
                  <div className="bento-card" style={{ padding: "12px 14px" }}>
                    <span className="kpi-card__label">Queue Wait / Exec</span>
                    <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                      {num(status.executor.avgQueueWaitUs)} / {num(status.executor.avgTaskDurationUs)} µs
                    </div>
                    <small className="muted-text">Average per completed task</small>
                  </div>
                </>
              )}
              {status?.iocp && (
                <div className="bento-card" style={{ padding: "12px 14px" }}>
                  <span className="kpi-card__label">IOCP Operations</span>
                  <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                    {num(status.iocp.completedOperations)}
                  </div>
                  <small className="muted-text tabular">Pending R/S: {num(status.iocp.pendingReceives)} / {num(status.iocp.pendingSends)}</small>
                </div>
              )}
              {status?.metrics?.latencyUs && (
                <div className="bento-card" style={{ padding: "12px 14px" }}>
                  <span className="kpi-card__label">Handler Latency</span>
                  <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                    p50 {num(status.metrics.latencyUs.p50)} µs
                  </div>
                  <small className="muted-text tabular">p95 {num(status.metrics.latencyUs.p95)} · p99 {num(status.metrics.latencyUs.p99)} µs</small>
                </div>
              )}
              {status?.metrics && (
                <div className="bento-card" style={{ padding: "12px 14px" }}>
                  <span className="kpi-card__label">Socket Bytes / Timeouts</span>
                  <div className="tabular" style={{ fontSize: "1.25rem", fontWeight: 700, marginTop: "4px" }}>
                    {num(Math.round((status.metrics.bytesSent ?? 0) / 1024))} KB sent
                  </div>
                  <small className="muted-text tabular">In: {num(Math.round((status.metrics.bytesReceived ?? 0) / 1024))} KB · Timeouts: {num(status.metrics.timeoutDisconnects ?? 0)}</small>
                </div>
              )}
            </div>
          </motion.section>
        )}
      </div>
    </motion.div>
  );
}
