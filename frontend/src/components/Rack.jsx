import { useEffect, useMemo, useState } from "react";
import { AnimatePresence, motion } from "framer-motion";
import { AnimatedNumber, ObsidianRadialGauge, RoundedBarChart, SemiGauge, TrafficChart } from "./charts.jsx";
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

const ArrowIcon = () => (
  <svg width="14" height="14" viewBox="0 0 20 20" fill="none" stroke="currentColor" strokeWidth="2" strokeLinecap="round" strokeLinejoin="round" aria-hidden="true">
    <path d="M5 15L15 5M7 5h8v8" />
  </svg>
);

// One Bento module per IOCP worker thread. Click any module to inspect its last request.
export function WorkerRack({ workerCount, acceptDepth, activeConnections, events }) {
  const now = useTick(250);
  const slots = Math.max(1, Math.min(64, workerCount || 24));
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
    <section className="bento-card rack" aria-label="IOCP worker modules">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Worker Pools &amp; Concurrency</h2>
            <MetricInfo label="Worker Pools">This server runs a fixed IOCP Worker Thread Pool (default: logical cores, max 256) paired with an AcceptEx Pre-Posted Socket Pool (default: worker count, max 1024) and per-connection keep-alive buffers. Each tile represents one IOCP worker thread.</MetricInfo>
          </div>
          <p className="module__sub">All project pools · click any worker module to inspect its last request</p>
        </div>
        <span className="module__tag tabular">{activeCount}/{slots} active</span>
      </div>
      <div className="pool-summary-strip tabular" aria-label="Server pools overview">
        <div className="pool-summary-chip">
          <span className="pool-summary-chip__dot pool-summary-chip__dot--good" />
          <div>
            <strong>IOCP Worker Pool</strong>
            <small>{slots} threads (2× cores · max 256)</small>
          </div>
        </div>
        <div className="pool-summary-chip">
          <span className="pool-summary-chip__dot pool-summary-chip__dot--accent" />
          <div>
            <strong>AcceptEx Queue</strong>
            <small>{acceptDepth ?? slots * 4} pre-posted (4× workers · max 1024)</small>
          </div>
        </div>
        <div className="pool-summary-chip">
          <span className="pool-summary-chip__dot pool-summary-chip__dot--dark" />
          <div>
            <strong>Active Connections</strong>
            <small>{num(activeConnections ?? 0)} open · 2 MiB send cap</small>
          </div>
        </div>
        <div className="pool-summary-chip">
          <span className="pool-summary-chip__dot pool-summary-chip__dot--muted" />
          <div>
            <strong>Event Ring Buffer</strong>
            <small>{Math.min(120, events.length)} / 120 slots</small>
          </div>
        </div>
      </div>
      <div className="worker-grid" role="group" aria-label={`${activeCount} of ${slots} IOCP worker modules active`}>
        {load.map((slot, i) => {
          const isSelected = selectedSlot === i;
          return (
            <button
              key={i}
              type="button"
              className={`worker-slot${isSelected ? " is-selected" : ""}`}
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
              <span className="worker-slot__count tabular">{slot.count ? `${slot.count} req` : "idle"}</span>
            </button>
          );
        })}
      </div>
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

// Streaming request activity feed
export function LogPrinter({ events, hidePolls, setHidePolls, onNav, onProbe404, isDemo, port = 8080 }) {
  const [expandedSeq, setExpandedSeq] = useState(null);
  const rows = events.filter((e) => !hidePolls || !POLL_PATHS.has(e.target)).slice(0, 8);
  return (
    <section className="bento-card logprinter" aria-label="Request log">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Request Activity</h2>
            <MetricInfo label="Request Activity">The server records every handled request into a 120-entry ring buffer at GET /api/events. Sequence gaps occur when dashboard polls are hidden.</MetricInfo>
          </div>
          <p className="module__sub">{isDemo ? "Simulated requests generated in browser" : "Live server event ring"} · click a row for details</p>
        </div>
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("events")}>Full log</button>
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
                initial={{ opacity: 0, y: -5 }}
                animate={{ opacity: 1, y: 0 }}
                exit={{ opacity: 0 }}
                transition={{ duration: 0.22, ease: EASE_OUT }}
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
                  <span className="log-line__time tabular">{e.durationUs != null ? `${(e.durationUs / 1000).toFixed(2)}ms` : clock(e.timestampMs)}</span>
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
                      <div className="log-detail__item"><em>RESP BYTES</em><strong>{fmtBytes(e.responseBytes)}</strong></div>
                      <div className="log-detail__item"><em>HANDLER</em><strong>{e.durationUs != null ? `${(e.durationUs / 1000).toFixed(2)} ms` : "—"}</strong></div>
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
        <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onProbe404?.()} title="Send one request to an unknown path to watch a 404">
          Probe 404
        </button>
      </div>
      <div className="try-box" aria-label="Try it yourself from a terminal">
        <span className="try-box__label">Quick cURL Test</span>
        <code>$ curl http://127.0.0.1:{port}/health</code>
        <code>$ curl -X POST -d 'hello iocp' http://127.0.0.1:{port}/echo</code>
      </div>
    </section>
  );
}

// Live open TCP sockets table
export function LiveSockets({ connections }) {
  const [selectedPeer, setSelectedPeer] = useState(null);
  const rows = (connections || []).slice(0, 6);
  const selected = rows.find((c, i) => (c.remoteEndpoint || `socket-${i}`) === selectedPeer) || null;

  return (
    <section className="bento-card sockets-module" aria-label="Live sockets">
      <div className="module__head">
        <div>
          <div className="module__title-row">
            <h2>Live Sockets</h2>
            <MetricInfo label="Live Sockets">Every open TCP socket associated with the completion port, sampled from GET /api/connections each poll. In demo mode these peers are simulated.</MetricInfo>
          </div>
          <p className="module__sub">Active TCP peers on the IOCP completion port</p>
        </div>
        <span className="module__tag tabular">{rows.length} open</span>
      </div>
      <div className="sockets-head tabular" aria-hidden="true">
        <span>Peer</span><span>Age</span><span>Reqs</span><span>In</span><span>Out</span>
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
                initial={{ opacity: 0, y: -4 }}
                animate={{ opacity: 1, y: 0 }}
                exit={{ opacity: 0 }}
                transition={{ duration: 0.2, ease: EASE_OUT }}
              >
                <span className="socket-row__peer">{c.remoteEndpoint || "—"}</span>
                <span className="muted-text">{hms(c.ageMs)}</span>
                <span><strong>{num(c.requestsServed)}</strong></span>
                <span className="muted-text">{fmtBytes(c.bytesIn)}</span>
                <span>{fmtBytes(c.bytesOut)}</span>
              </motion.button>
            );
          })}
        </AnimatePresence>
        {!rows.length && <p className="feed-empty">No open sockets right now.</p>}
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

// Flagship Light-Mode Bento Grid Overview
export function HomeView({
  mode, connState, status, history, events, connections, lastPollMs,
  hidePolls, setHidePolls, onNav, onFire, metric, setMetric, sessionStart,
}) {
  const now = useTick(1000);
  const isDemo = mode === "demo";
  const m = status?.metrics;
  const p = status?.process;
  const s = status?.server;
  const last = history[history.length - 1] || {};
  const errRate = m?.requests ? (m.errorResponses / m.requests) * 100 : 0;
  const healthPct = Math.max(0, Math.min(100, 100 - errRate));

  const workerSlots = Math.max(1, Math.min(64, s?.workerCount || 24));
  const activeWorkers = useMemo(() => {
    const active = new Set();
    for (const e of events) {
      if (now - e.timestampMs <= 2500) active.add(((e.seq % workerSlots) + workerSlots) % workerSlots);
    }
    return active.size;
  }, [events, now, workerSlots]);
  const workerPct = Math.round((activeWorkers / workerSlots) * 100);

  const routeEntries = useMemo(() => {
    return Object.entries(m?.requestsByRoute || {}).sort((a, b) => b[1] - a[1]).slice(0, 6);
  }, [m]);

  const sub = mode === "checking"
    ? "Connecting to the C++ backend…"
    : mode === "demo"
      ? "Simulated telemetry running in-browser. Launch http_server.exe locally to stream live IOCP metrics."
      : connState === "reconnecting"
        ? "Backend unreachable — showing last known telemetry while retrying."
        : "Real-time counters, sockets, and request logs from your Windows IOCP HTTP/1.1 server.";

  return (
    <div className="bento-overview">
      {/* Page Title & Live Meta Pills */}
      <div className="hero-header">
        <div>
          <h1>{s ? `Unit ${s.port} Dashboard` : "Server Dashboard"}</h1>
          <p className="view-sub">{sub}</p>
        </div>
        <div className="hero-meta-pills tabular">
          <span className="meta-pill">Listen <strong>{s ? `${s.bindAddress}:${s.port}` : "—"}</strong></span>
          <span className="meta-pill">PID <strong>{s ? (isDemo ? "SIM" : s.pid) : "—"}</strong></span>
          <span className="meta-pill">Up <strong>{s?.startedAtMs ? hms(now - s.startedAtMs) : "—"}</strong></span>
          <span className="meta-pill">Session <strong>{hms(now - sessionStart)}</strong></span>
          <span className="meta-pill">Poll <strong>{lastPollMs == null ? "—" : `${lastPollMs.toFixed(1)} ms`}</strong></span>
        </div>
      </div>

      {/* Pill Quick-Dispatch Strip — Instant Proof of Speed */}
      <div className="dispatch-strip" role="region" aria-label="Quick request triggers">
        <div className="dispatch-strip__left">
          <span className="dispatch-strip__label">Proof of Speed</span>
          <button type="button" className="ghost-btn ghost-btn--sm" onClick={() => onFire(1, false)}>GET /health</button>
          <button type="button" className="ghost-btn ghost-btn--sm" onClick={() => onFire(1, true)}>Probe 404</button>
          <button type="button" className="coral-btn" style={{ height: 30, padding: "0 14px", fontSize: 12 }} onClick={() => onFire(25, false)}>Burst ×25</button>
          <button type="button" className="primary-btn" style={{ height: 30, padding: "0 14px", fontSize: 12 }} onClick={() => onFire(100, false)}>Stress ×100</button>
        </div>
        <div className="dispatch-strip__left">
          <button type="button" className="ghost-btn ghost-btn--sm" onClick={() => onNav("routes")}>Explore Routes</button>
          <button type="button" className="ghost-btn ghost-btn--sm" onClick={() => onNav("benchmark")}>Full Load Test →</button>
        </div>
      </div>

      {/* Row 1: Hero Bento KPI Strip (12 columns) */}
      <div className="bento-grid-12 led-row">
        {/* Hero Card 1: Total Requests */}
        <section className="bento-card hero-kpi col-3">
          <div className="hero-kpi__top">
            <span className="hero-kpi__label">
              Total Requests
              <MetricInfo label="Total Requests">Lifetime total of handled requests from GET /api/status → metrics.requests.</MetricInfo>
            </span>
            <button type="button" className="card-arrow-btn" onClick={() => onNav("events")} aria-label="Open event feed"><ArrowIcon /></button>
          </div>
          <AnimatedNumber value={m?.requests ?? 0} format={num} className="hero-kpi__val tabular" />
          <div className="hero-kpi__foot">
            <span className="delta-pill delta-pill--good tabular">
              {Number.isFinite(last.rps) ? `+${fmtRate(last.rps, " req/s")}` : "Active"}
            </span>
            {isDemo && <span className="sim-pill">SIM</span>}
          </div>
        </section>

        {/* Hero Card 2: Signature Obsidian Spotlight Card */}
        <section className="bento-card bento-card--obsidian hero-kpi col-3">
          <div className="hero-kpi__top">
            <span className="hero-kpi__label">
              Live Throughput
              <MetricInfo label="Live Throughput">Response bytes generated per second, derived between polls.</MetricInfo>
            </span>
            <button type="button" className="card-arrow-btn card-arrow-btn--dark" onClick={() => onNav("performance")} aria-label="Open performance"><ArrowIcon /></button>
          </div>
          <AnimatedNumber value={Number.isFinite(last.bps) ? last.bps : 0} format={fmtBytes} className="hero-kpi__val tabular" />
          <div className="hero-kpi__foot">
            <span className="delta-pill delta-pill--dark tabular">
              {num(status?.activeConnections ?? 0)} open · {s?.acceptDepth ?? "—"} AcceptEx
            </span>
            {isDemo && <span className="sim-pill">SIM</span>}
          </div>
        </section>

        {/* Hero Card 3: Segmented Semi-Circle Health Gauge */}
        <section className="bento-card col-3" style={{ gap: 8, alignContent: "center" }}>
          <div className="hero-kpi__top">
            <span className="hero-kpi__label">Response Health</span>
            <span className={`delta-pill ${errRate > 5 ? "delta-pill--bad" : "delta-pill--coral"} tabular`}>
              {errRate.toFixed(1)}% err
            </span>
          </div>
          <SemiGauge
            pct={healthPct}
            valueLabel={`${healthPct.toFixed(1)}%`}
            caption={m ? `${num(m.errorResponses)} errors of ${num(m.requests)}` : "Waiting…"}
          />
        </section>

        {/* Hero Card 4: Process Stats Nested Bento Grid (includes Peak RSS & Ingress Bytes) */}
        <section className="bento-card col-3" style={{ gap: 10 }}>
          <div className="hero-kpi__top">
            <span className="hero-kpi__label">Engine Telemetry</span>
            {isDemo && <span className="sim-pill">SIM</span>}
          </div>
          <div className="proc-bento-grid tabular">
            <div className="proc-mini"><em>CPU</em><strong>{Number.isFinite(last.cpu) ? `${last.cpu.toFixed(1)}%` : "—"}</strong></div>
            <div className="proc-mini"><em>Threads</em><strong>{p ? num(p.threadCount) : "—"}</strong></div>
            <div className="proc-mini"><em>Peak RSS</em><strong>{p ? fmtBytes(p.peakWorkingSetBytes) : "—"}</strong></div>
            <div className="proc-mini"><em>Body In</em><strong>{m ? fmtBytes(m.requestBodyBytes) : "—"}</strong></div>
            <div className="proc-mini"><em>Handles</em><strong>{p ? num(p.handleCount) : "—"}</strong></div>
            <div className="proc-mini"><em>Dropped</em><strong>{m ? num(m.routeTrackingDropped ?? 0) : "—"}</strong></div>
          </div>
        </section>
      </div>

      {/* Row 2: WORKER QUEUES FRONT & CENTER (8 cols) + Obsidian Utilization Ring (4 cols) */}
      <div className="bento-grid-12">
        <div className="col-8">
          <WorkerRack
            workerCount={s?.workerCount}
            acceptDepth={s?.acceptDepth}
            activeConnections={status?.activeConnections}
            events={events}
          />
        </div>

        <section className="bento-card bento-card--obsidian col-4" style={{ alignContent: "space-between" }} aria-label="Worker utilization ring">
          <div className="module__head">
            <div>
              <h2>Worker Utilization</h2>
              <p className="module__sub">{activeWorkers} of {workerSlots} IOCP threads active</p>
            </div>
            <span className="delta-pill delta-pill--dark tabular">{s?.acceptDepth ?? workerSlots} AcceptEx</span>
          </div>
          <ObsidianRadialGauge
            pct={workerPct}
            label={`${workerPct}%`}
            sublabel="Active pool"
          />
          <div className="hero-kpi__foot">
            <span className="hero-kpi__sub tabular">Private: {p ? fmtBytes(p.privateBytes) : "—"}</span>
            <button type="button" className="ghost-btn ghost-btn--sm" style={{ background: "rgba(255,255,255,0.1)", borderColor: "rgba(255,255,255,0.16)", color: "#fff" }} onClick={() => onNav("architecture")}>
              System map
            </button>
          </div>
        </section>
      </div>

      {/* Row 3: Traffic Area Chart (12 cols) */}
      <div className="bento-grid-12">
        <section className="bento-card chart-module col-12" aria-label="Traffic chart">
          <div className="module__head">
            <div>
              <div className="module__title-row">
                <h2>Traffic Oscilloscope</h2>
                <MetricInfo label="Traffic Oscilloscope">Counter growth between polls divided by elapsed seconds. Hover or use arrow keys to inspect any sample.</MetricInfo>
              </div>
              <p className="module__sub">{isDemo ? "Simulated live rate · generated in browser" : "Derived from live server counters"}</p>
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

      {/* Row 4: Live Sockets (6 cols) + Request Activity (6 cols) */}
      <div className="bento-grid-12">
        <div className="col-6">
          <LiveSockets connections={connections} />
        </div>
        <div className="col-6">
          <LogPrinter
            events={events}
            hidePolls={hidePolls}
            setHidePolls={setHidePolls}
            onNav={onNav}
            onProbe404={() => onFire(1, true)}
            isDemo={isDemo}
            port={s?.port ?? 8080}
          />
        </div>
      </div>

      {/* Row 5: Route Distribution Rounded Bar Chart (8 cols) + Status Breakdown (4 cols) */}
      <div className="bento-grid-12">
        <section className="bento-card col-8" aria-label="Route hit distribution">
          <div className="module__head">
            <div>
              <h2>Route Distribution</h2>
              <p className="module__sub">Top endpoints ranked by lifetime hit count</p>
            </div>
            <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onNav("routes")}>All routes</button>
          </div>
          <RoundedBarChart entries={routeEntries} />
        </section>

        <section className="bento-card col-4" aria-label="Responses by status">
          <div className="module__head">
            <div>
              <h2>Status Codes</h2>
              <p className="module__sub">Lifetime responses by class</p>
            </div>
          </div>
          <div className="route-bars">
            {m && Object.entries(m.responsesByStatus || {}).length > 0 ? (
              (() => {
                const entries = Object.entries(m.responsesByStatus).sort((a, b) => Number(a[0]) - Number(b[0]));
                const totalResp = entries.reduce((sum, [, c]) => sum + c, 0) || 1;
                return entries.map(([code, count]) => {
                  const pct = (count / totalResp) * 100;
                  const tone = Number(code) >= 500 ? "err" : Number(code) >= 400 ? "warn" : "ok";
                  return (
                    <div key={code}>
                      <div className="route-bar__row">
                        <span className={`status-badge ${statusClass(Number(code))}`}>{code}</span>
                        <span className="tabular">{num(count)} · {pct.toFixed(1)}%</span>
                      </div>
                      <div className="route-bar__track">
                        <motion.div
                          className={`route-bar__fill route-bar__fill--${tone}`}
                          animate={{ width: `${Math.max(2, pct)}%` }}
                          transition={{ type: "spring", stiffness: 120, damping: 26 }}
                        />
                      </div>
                    </div>
                  );
                });
              })()
            ) : (
              <span className="muted-text">Waiting for telemetry…</span>
            )}
          </div>
        </section>
      </div>

      {/* Row 6: Feature Showcase Grid (Surfacing Every Capability & Multi-Theme View) */}
      <section className="bento-card" aria-label="Server capabilities showcase">
        <div className="module__head">
          <div>
            <h2>Core Server Capabilities</h2>
            <p className="module__sub">Jump straight into any specialized engineering view</p>
          </div>
          <span className="theme-tag">5 Distinct Themes</span>
        </div>
        <div className="showcase-grid">
          <button type="button" className="showcase-tile" onClick={() => onNav("performance")}>
            <div className="showcase-tile__head">
              <strong>Performance &amp; Telemetry</strong>
              <span className="showcase-tile__metric">Obsidian</span>
            </div>
            <p>Dark oscilloscope console for connections, CPU, response bytes/s, and ingress body bytes/s.</p>
          </button>
          <button type="button" className="showcase-tile" onClick={() => onNav("benchmark")}>
            <div className="showcase-tile__head">
              <strong>Concurrency Load Tester</strong>
              <span className="showcase-tile__metric">p50/p95/p99</span>
            </div>
            <p>Fire 50–500 parallel requests with up to 50 concurrent workers and watch latency live.</p>
          </button>
          <button type="button" className="showcase-tile" onClick={() => onNav("events")}>
            <div className="showcase-tile__head">
              <strong>Event Ring &amp; Handler Timings</strong>
              <span className="showcase-tile__metric">120 ring</span>
            </div>
            <p>Editorial Crimson feed showing method, status, bytes, and server durationUs timings with CSV export.</p>
          </button>
          <button type="button" className="showcase-tile" onClick={() => onNav("routes")}>
            <div className="showcase-tile__head">
              <strong>All 6 HTTP Endpoints</strong>
              <span className="showcase-tile__metric">/api/*</span>
            </div>
            <p>Live hit counts, share bars, cURL snippets, and /api/connections socket inspection.</p>
          </button>
          <button type="button" className="showcase-tile" onClick={() => onNav("architecture")}>
            <div className="showcase-tile__head">
              <strong>IOCP Pipeline &amp; Simulator</strong>
              <span className="showcase-tile__metric">Studio Indigo</span>
            </div>
            <p>Step through AcceptEx → IOCP Queue → HttpParser → Router → WSASend with a live request.</p>
          </button>
          <button type="button" className="showcase-tile" onClick={() => onNav("docs")}>
            <div className="showcase-tile__head">
              <strong>Docs &amp; Build Reference</strong>
              <span className="showcase-tile__metric">Nordic Mint</span>
            </div>
            <p>Zero-dependency C++20 build commands, protocol limits, and copyable cURL examples.</p>
          </button>
        </div>
      </section>
    </div>
  );
}
