import { useEffect, useMemo, useRef, useState } from "react";
import { AnimatePresence, motion } from "framer-motion";
import { AnimatedNumber, TrafficChart } from "./charts.jsx";
import { MetricInfo } from "./Chrome.jsx";
import { POLL_PATHS } from "../lib/useServer.js";
import { clock, fmtBytes, fmtRate, hms, num, statusClass } from "../lib/format.js";

const EASE_OUT = [0.22, 1, 0.36, 1];

function useTick(ms) {
  const [now, setNow] = useState(Date.now());
  useEffect(() => {
    const id = setInterval(() => setNow(Date.now()), ms);
    return () => clearInterval(id);
  }, [ms]);
  return now;
}

// LED display well: engraved label above an inset dark well with glowing digits.
function LedDisplay({ label, value, format, sub, tone = "green", badge, info }) {
  const prevRef = useRef(value);
  const [pulsing, setPulsing] = useState(false);

  useEffect(() => {
    if (prevRef.current === value) return;
    prevRef.current = value;
    setPulsing(true);
    const id = setTimeout(() => setPulsing(false), 450);
    return () => clearTimeout(id);
  }, [value]);

  return (
    <div className="led-display">
      <div className="led-display__label">
        <span>{label}</span>
        {info && <MetricInfo label={label}>{info}</MetricInfo>}
        {badge}
      </div>
      <div className={`led-display__well led-display__well--${tone}${pulsing ? " led-display__well--pulse" : ""}`}>
        <AnimatedNumber value={value} format={format} className="led-display__value tabular" />
      </div>
      {sub && <div className="led-display__sub tabular">{sub}</div>}
    </div>
  );
}

const rackContainer = {
  hidden: {},
  show: { transition: { staggerChildren: 0.055 } },
};
const slotVariant = {
  hidden: { opacity: 0.25, y: 8 },
  show: { opacity: 1, y: 0, transition: { duration: 0.35, ease: EASE_OUT } },
};

// One module per IOCP worker thread. A module's LED lights when a request
// completed on it recently (deterministic mapping: seq % slots), amber when
// that request was an error. Activity is derived from the real event feed.
export function WorkerRack({ workerCount, events }) {
  const now = useTick(250);
  const slots = Math.max(1, Math.min(32, workerCount || 12));
  const [selectedSlot, setSelectedSlot] = useState(null);

  const load = useMemo(() => {
    const counts = new Array(slots).fill(0);
    const errSlots = new Set();
    const lastEvents = new Array(slots).fill(null);
    for (const e of events) {
      const idx = ((e.seq % slots) + slots) % slots;
      if (!lastEvents[idx] || e.seq > lastEvents[idx].seq) lastEvents[idx] = e;
      if (now - e.timestampMs > 2500) continue;
      counts[idx] += 1;
      if (e.status >= 400) errSlots.add(idx);
    }
    return counts.map((c, i) => ({ count: c, err: errSlots.has(i), last: lastEvents[i] }));
  }, [events, now, slots]);

  const activeCount = load.filter((l) => l.count > 0).length;
  const inspected = selectedSlot !== null && load[selectedSlot] ? load[selectedSlot] : null;

  return (
    <section className="module rack" aria-label="IOCP worker modules">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Worker queue</h2>
            <MetricInfo label="Worker queue">Each module is one IOCP worker thread from a fixed thread pool. A module lights when a request completed on it within the last 2.5s (mapped deterministically from the event sequence); amber means that request was an error. Click any module to inspect its last handled request.</MetricInfo>
          </div>
          <p className="module__sub">One module per IOCP worker thread · click a module to inspect</p>
        </div>
        <span className="module__tag tabular">{activeCount}/{slots} active</span>
      </div>
      <motion.div
        className="worker-grid"
        variants={rackContainer}
        initial="hidden"
        animate="show"
        role="group"
        aria-label={`${activeCount} of ${slots} IOCP worker modules handled requests recently`}
      >
        {load.map((slot, i) => {
          const isSelected = selectedSlot === i;
          return (
            <motion.button
              key={i}
              type="button"
              className={`worker-slot${isSelected ? " is-selected" : ""}`}
              variants={slotVariant}
              aria-pressed={isSelected}
              onClick={() => setSelectedSlot(isSelected ? null : i)}
            >
              <span className="worker-slot__label tabular">W{String(i + 1).padStart(2, "0")}</span>
              <span
                className={`worker-slot__led${slot.count > 0 ? (slot.err ? " is-err" : " is-live") : ""}`}
                aria-hidden="true"
              />
              <span className="worker-slot__bar">
                <motion.span
                  className="worker-slot__bar-fill"
                  animate={{ width: `${Math.min(100, slot.count * 38)}%` }}
                  transition={{ type: "spring", stiffness: 160, damping: 26 }}
                />
              </span>
              <span className="worker-slot__count tabular">{slot.count || ""}</span>
            </motion.button>
          );
        })}
      </motion.div>
      <AnimatePresence>
        {inspected && (
          <motion.div
            className="worker-inspect tabular"
            initial={{ opacity: 0, height: 0 }}
            animate={{ opacity: 1, height: "auto" }}
            exit={{ opacity: 0, height: 0 }}
            transition={{ duration: 0.18, ease: EASE_OUT }}
          >
            <span><strong>W{String(selectedSlot + 1).padStart(2, "0")}</strong> · {inspected.count} recent</span>
            {inspected.last ? (
              <span>last: <code>{inspected.last.method} {inspected.last.target}</code> → <span className={`status-badge ${statusClass(inspected.last.status)}`}>{inspected.last.status}</span></span>
            ) : (
              <span className="muted-text">idle — no requests recorded on this slot yet</span>
            )}
          </motion.div>
        )}
      </AnimatePresence>
    </section>
  );
}

// The request log as a line-printer strip: newest lines print in at the top.
export function LogPrinter({ events, hidePolls, setHidePolls, onNav, onProbe404, isDemo, port = 8080 }) {
  const [expandedSeq, setExpandedSeq] = useState(null);
  const rows = events.filter((e) => !hidePolls || !POLL_PATHS.has(e.target)).slice(0, 11);
  return (
    <section className="module logprinter" aria-label="Request log">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Request log</h2>
            <MetricInfo label="Request log">The server records every handled request (method, path, status, byte sizes) into a 120-entry ring buffer at GET /api/events. Sequence gaps appear when Hide-polls filters out the dashboard's own polling — that is expected, not data loss.</MetricInfo>
          </div>
          <p className="module__sub">{isDemo ? "Simulated lines · generated in browser" : "Printed by the server as requests complete"} · click any row to inspect</p>
        </div>
      </div>
      <div className="logprinter__strip" aria-label="Recent server events">
        <AnimatePresence initial={false}>
          {rows.map((e) => {
            const isExpanded = expandedSeq === e.seq;
            return (
              <motion.div
                key={e.seq}
                className={`log-row${isExpanded ? " log-row--expanded" : ""}`}
                layout
                initial={{ opacity: 0, y: -6 }}
                animate={{ opacity: 1, y: 0 }}
                exit={{ opacity: 0 }}
                transition={{ duration: 0.3, ease: EASE_OUT }}
              >
                <button
                  type="button"
                  className="log-line"
                  aria-expanded={isExpanded}
                  onClick={() => setExpandedSeq(isExpanded ? null : e.seq)}
                >
                  <span className="log-line__seq tabular">#{e.seq}</span>
                  <span className={`method-tag method-tag--${e.method}`}>{e.method}</span>
                  <span className="log-line__target"><strong>{e.target}</strong></span>
                  <span className={`status-badge ${statusClass(e.status)}`}>{e.status}</span>
                  <span className="log-line__time tabular">{clock(e.timestampMs)}</span>
                </button>
                <AnimatePresence>
                  {isExpanded && (
                    <motion.div
                      className="log-detail tabular"
                      initial={{ opacity: 0, height: 0 }}
                      animate={{ opacity: 1, height: "auto" }}
                      exit={{ opacity: 0, height: 0 }}
                      transition={{ duration: 0.18, ease: EASE_OUT }}
                    >
                      <div className="log-detail__item"><em>METHOD</em><strong>{e.method}</strong></div>
                      <div className="log-detail__item"><em>TARGET</em><strong>{e.target}</strong></div>
                      <div className="log-detail__item"><em>STATUS</em><span className={`status-badge ${statusClass(e.status)}`}>{e.status}</span></div>
                      <div className="log-detail__item"><em>REQ BYTES</em><strong>{fmtBytes(e.requestBodyBytes ?? 0)}</strong></div>
                      <div className="log-detail__item"><em>RESP BYTES</em><strong>{fmtBytes(e.responseBytes ?? 0)}</strong></div>
                      <div className="log-detail__item"><em>TIME</em><strong>{clock(e.timestampMs)}</strong></div>
                    </motion.div>
                  )}
                </AnimatePresence>
              </motion.div>
            );
          })}
        </AnimatePresence>
        {!rows.length && <p className="feed-empty">No lines yet. Fire test hits, or curl the server from a terminal.</p>}
      </div>
      <div className="logprinter__controls">
        <label className="check-label">
          <input type="checkbox" checked={hidePolls} onChange={(e) => setHidePolls(e.target.checked)} /> Hide dashboard polls
        </label>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onProbe404?.()} title="Send one request to an unknown path so you can watch a 404 print here">
          Probe a 404
        </button>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("events")}>Full log</button>
      </div>
      <div className="try-box" aria-label="Try it yourself from a terminal">
        <span className="try-box__label">Try it — then watch this log</span>
        <code>$ curl http://127.0.0.1:{port}/health</code>
        <code>$ curl -X POST -d 'hello iocp' http://127.0.0.1:{port}/echo</code>
        <code>$ curl http://127.0.0.1:{port}/api/connections</code>
      </div>
    </section>
  );
}

// Every open TCP socket on the IOCP right now, from GET /api/connections:
// peer endpoint, age, requests served and byte counters ticking live.
export function LiveSockets({ connections }) {
  const [selectedPeer, setSelectedPeer] = useState(null);
  const rows = (connections || []).slice(0, 8);
  const selected = rows.find((c, i) => (c.remoteEndpoint || `socket-${i}`) === selectedPeer) || null;

  return (
    <section className="module sockets-module" aria-label="Live sockets">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Live sockets</h2>
            <MetricInfo label="Live sockets">Every open TCP socket associated with the completion port, sampled from GET /api/connections each poll. Counts, ages and byte counters are tracked per connection by the server (bytes received on WSARecv completions, bytes sent on WSASend). In demo mode these peers are simulated.</MetricInfo>
          </div>
          <p className="module__sub">Open a terminal, loop some curl requests, and watch a row appear here · click a socket to inspect</p>
        </div>
        <span className="module__tag tabular">{rows.length} open</span>
      </div>
      <div className="sockets-head tabular" aria-hidden="true">
        <span>PEER</span><span>AGE</span><span>REQUESTS</span><span>BYTES IN</span><span>BYTES OUT</span>
      </div>
      <div className="sockets-list">
        <AnimatePresence initial={false}>
          {rows.map((c, i) => {
            const key = c.remoteEndpoint || `socket-${i}`;
            const isSelected = selectedPeer === key;
            return (
              <motion.button
                key={key}
                type="button"
                className={`socket-row tabular${isSelected ? " is-selected" : ""}`}
                aria-pressed={isSelected}
                onClick={() => setSelectedPeer(isSelected ? null : key)}
                layout
                initial={{ opacity: 0, y: -6 }}
                animate={{ opacity: 1, y: 0 }}
                exit={{ opacity: 0 }}
                transition={{ duration: 0.25, ease: EASE_OUT }}
              >
                <span className="socket-row__peer">{c.remoteEndpoint || "—"}</span>
                <span>{hms(c.ageMs)}</span>
                <span>{num(c.requestsServed)}</span>
                <span>{fmtBytes(c.bytesIn)}</span>
                <span>{fmtBytes(c.bytesOut)}</span>
              </motion.button>
            );
          })}
        </AnimatePresence>
        {!rows.length && <p className="feed-empty">No open sockets right now (this panel polls every second, so rows appear and vanish quickly).</p>}
      </div>
      <AnimatePresence>
        {selected && (
          <motion.div
            className="socket-detail tabular"
            initial={{ opacity: 0, height: 0 }}
            animate={{ opacity: 1, height: "auto" }}
            exit={{ opacity: 0, height: 0 }}
            transition={{ duration: 0.18, ease: EASE_OUT }}
          >
            <span><strong>{selected.remoteEndpoint || "—"}</strong></span>
            <span>age {hms(selected.ageMs)}</span>
            <span>{num(selected.requestsServed)} reqs</span>
            <span>in {fmtBytes(selected.bytesIn)}</span>
            <span>out {fmtBytes(selected.bytesOut)}</span>
          </motion.div>
        )}
      </AnimatePresence>
    </section>
  );
}

export function HomeView({
  mode, connState, status, history, events, connections, lastPollMs, cores,
  hidePolls, setHidePolls, onNav, onFire, metric, setMetric, sessionStart,
}) {
  const now = useTick(1000);
  const isDemo = mode === "demo";
  const m = status?.metrics;
  const p = status?.process;
  const s = status?.server;
  const last = history[history.length - 1] || {};
  const errRate = m?.requests ? (m.errorResponses / m.requests) * 100 : 0;
  const simBadge = isDemo ? <span className="led-badge">SIM</span> : null;

  const sub = mode === "checking"
    ? "Connecting to the C++ backend…"
    : mode === "demo"
      ? "No C++ backend answered — this is a simulation generated in your browser. Run http_server.exe locally to see real data."
      : connState === "reconnecting"
        ? "Live backend unreachable — showing last known data and retrying every second."
        : "Real counters and events from the running server. Open a terminal and curl it — watch the log printer respond.";

  return (
    <div className="home-grid">
      <div className="home-head">
        <div>
          <h1>{s ? `Unit ${s.port}` : "Server unit"}</h1>
          <p className="view-sub">{sub}</p>
        </div>
        <div className="home-head__meta tabular">
          <span>LISTEN <strong>{s ? `${s.bindAddress}:${s.port}` : "—"}</strong></span>
          <span>PID <strong>{s ? (isDemo ? "SIM" : s.pid) : "—"}</strong></span>
          <span>UP <strong>{s?.startedAtMs ? hms(now - s.startedAtMs) : "—"}</strong></span>
          <span>SESSION <strong>{hms(now - sessionStart)}</strong></span>
          <span>POLL <strong>{lastPollMs == null ? "—" : `${lastPollMs.toFixed(1)} ms`}</strong></span>
        </div>
      </div>

      <div className="quick-fire" role="region" aria-label="Quick request triggers">
        <span className="quick-fire__label">DISPATCH</span>
        <div className="quick-fire__actions">
          <button type="button" className="quick-fire__btn" onClick={() => onFire(1, false)}>GET /health</button>
          <button type="button" className="quick-fire__btn" onClick={() => onFire(1, true)}>GET /missing (404)</button>
          <button type="button" className="quick-fire__btn quick-fire__btn--accent" onClick={() => onFire(25, false)}>Burst ×25</button>
          <button type="button" className="quick-fire__btn" onClick={() => onNav("routes")}>Test routes…</button>
        </div>
      </div>

      <div className="led-row">
        <LedDisplay
          label="Total requests"
          value={m?.requests ?? 0}
          format={num}
          sub={Number.isFinite(last.rps) ? `+${fmtRate(last.rps, " req/s")} at last poll` : "since process start"}
          badge={simBadge}
          info="Every request the server finishes counts once. Live source: GET /api/status → metrics.requests (process-lifetime total)."
        />
        <LedDisplay
          label="Throughput"
          value={Number.isFinite(last.bps) ? last.bps : 0}
          format={(v) => fmtBytes(v)}
          sub={`total generated ${m ? fmtBytes(m.responseBytesGenerated) : "—"}`}
          tone="amber"
          badge={simBadge}
          info="Response bytes generated per second, derived from counter growth between polls (metrics.responseBytesGenerated). It is generated volume, not NIC throughput."
        />
        <LedDisplay
          label="Error rate"
          value={errRate}
          format={(v) => `${v.toFixed(1)}%`}
          sub={m ? `${num(m.errorResponses)} errors of ${num(m.requests)}` : "—"}
          tone={errRate > 5 ? "red" : "green"}
          badge={simBadge}
          info="Share of all responses with status 4xx/5xx since process start (errorResponses ÷ requests) — not a rolling-window rate."
        />
        <LedDisplay
          label="Connections"
          value={status?.activeConnections ?? 0}
          format={num}
          sub={isDemo ? "simulated snapshot" : "live · GET /api/status"}
          badge={simBadge}
          info="Sockets currently open on the IOCP completion port. The dashboard's own polling briefly opens connections too."
        />
        <div className="led-display led-display--proc">
          <div className="led-display__label"><span>Process</span></div>
          <div className="proc-readout tabular">
            <span><em>CPU</em><strong>{Number.isFinite(last.cpu) ? `${last.cpu.toFixed(1)}%` : "—"}</strong></span>
            <span><em>WORKING SET</em><strong>{p ? fmtBytes(p.workingSetBytes) : "—"}</strong></span>
            <span><em>THREADS</em><strong>{p ? num(p.threadCount) : "—"}</strong></span>
            <span><em>HANDLES</em><strong>{p ? num(p.handleCount) : "—"}</strong></span>
            <span><em>PRIVATE</em><strong>{p ? fmtBytes(p.privateBytes) : "—"}</strong></span>
            <span><em>RESP BYTES</em><strong>{m ? fmtBytes(m.responseBytesGenerated) : "—"}</strong></span>
          </div>
        </div>
      </div>

      <LiveSockets connections={connections} />

      <div className="home-main">
        <div className="home-main__left">
          <WorkerRack workerCount={s?.workerCount} events={events} />
          <section className="module chart-module" aria-label="Traffic chart">
            <div className="module__head">
              <div>
                <div className="module__title-row">
                  <h2>Traffic oscilloscope</h2>
                  <MetricInfo label="Traffic oscilloscope">Each point is counter growth between two polls divided by elapsed seconds, for the metric selected above. Vertical scale auto-fits the window (tick labels at right). Spikes usually mean a burst: try Fire 25 test hits. Hover, or focus the chart and use arrow keys, to inspect a sample.</MetricInfo>
                </div>
                <p className="module__sub">{isDemo ? "Simulated rate · generated in browser" : "Derived from server counters between polls"}</p>
              </div>
              <div className="segmented" role="group" aria-label="Traffic metric">
                {[["rps", "REQ/S", "dot--req"], ["bps", "BYTES/S", "dot--bytes"], ["eps", "ERR/S", "dot--err"]].map(([key, label, dot]) => (
                  <button
                    key={key}
                    type="button"
                    className={`segmented__btn${metric === key ? " is-active" : ""}`}
                    aria-pressed={metric === key}
                    onClick={() => setMetric(key)}
                  >
                    {metric === key && (
                      <motion.span className="segmented__pill" layoutId="metric-pill" transition={{ type: "spring", stiffness: 480, damping: 40 }} aria-hidden="true" />
                    )}
                    <span className={`dot ${dot}`} aria-hidden="true" />
                    <span className="segmented__label">{label}</span>
                  </button>
                ))}
              </div>
            </div>
            <div className="chart-well">
              <TrafficChart history={history} metric={metric} />
            </div>
          </section>
        </div>

        <div className="home-main__right">
          <LogPrinter
            events={events}
            hidePolls={hidePolls}
            setHidePolls={setHidePolls}
            onNav={onNav}
            onProbe404={() => onFire(1, true)}
            isDemo={isDemo}
            port={s?.port ?? 8080}
          />
          <section className="module" aria-label="Requests by route and status">
            <div className="module__head">
              <div>
                <h2>Route tally</h2>
                <p className="module__sub">Server-side counters, process lifetime</p>
              </div>
              <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("routes")}>All routes</button>
            </div>
            <div className="route-bars">
              {m && Object.entries(m.requestsByRoute || {}).length > 0 ? (
                Object.entries(m.requestsByRoute).sort((a, b) => b[1] - a[1]).slice(0, 6).map(([path, count]) => (
                  <div key={path}>
                    <div className="route-bar__row">
                      <span>{path}</span>
                      <span className="tabular">{num(count)} · {m.requests ? ((count / m.requests) * 100).toFixed(1) : 0}%</span>
                    </div>
                    <div className="route-bar__track">
                      <motion.div
                        className="route-bar__fill"
                        animate={{ width: `${(count / Math.max(1, ...Object.values(m.requestsByRoute))) * 100}%` }}
                        transition={{ type: "spring", stiffness: 120, damping: 26 }}
                      />
                    </div>
                  </div>
                ))
              ) : (
                <span className="muted-text">No requests recorded yet.</span>
              )}
            </div>
            <h3 className="sub-head">Responses by status</h3>
            <div className="status-chips">
              {m && Object.entries(m.responsesByStatus || {}).length > 0 ? (
                Object.entries(m.responsesByStatus)
                  .sort((a, b) => Number(a[0]) - Number(b[0]))
                  .map(([code, count]) => (
                    <span key={code} className={`status-badge ${statusClass(Number(code))}`}>{code} × {num(count)}</span>
                  ))
              ) : (
                <span className="muted-text">Waiting for telemetry…</span>
              )}
            </div>
          </section>
        </div>
      </div>
    </div>
  );
}
