import { useEffect, useMemo, useRef, useState } from "react";
import { AnimatePresence, motion } from "framer-motion";

const SPRING = { type: "spring", stiffness: 320, damping: 34 };

const NAV = [
  ["overview", "Overview"],
  ["project", "Project"],
  ["events", "Event feed"],
  ["routes", "Routes"],
  ["benchmark", "Load test"],
  ["performance", "Performance"],
  ["architecture", "System map"],
  ["docs", "Docs"],
];

// Left module rail: nameplate, view selector with sliding indicator, and the
// console controls stacked as hardware switches.
export function Rail({
  view, onNav, mode, connState, onModePill, pollMs, setPollMs,
  paused, onTogglePause, onRefresh, refreshing, onFire, onTest,
  onOpenPalette, onOpenHelp, eventsCount, onStartTour,
}) {
  const pillState = mode === "checking" ? "checking" : mode === "demo" ? "demo" : connState === "reconnecting" ? "reconnecting" : "live";
  const pillText =
    pillState === "checking" ? "Probing backend" :
    pillState === "demo" ? "DEMO · simulated" :
    pillState === "reconnecting" ? "Reconnecting…" : "LIVE · C++ backend";

  return (
    <aside className="rail" aria-label="Console controls">
      <div className="nameplate">
        <span className="brandmark" aria-hidden="true">
          <svg viewBox="0 0 24 24" fill="none"><path d="M4 20V10M9.3 20V4M14.7 20v-8M20 20V7" strokeWidth="2.4" strokeLinecap="square" /></svg>
        </span>
        <div className="nameplate__copy">
          <strong>IOCP·8080</strong>
          <small>HTTP/1.1 SERVER UNIT</small>
        </div>
        <motion.span
          className={`power-led power-led--${pillState}`}
          aria-hidden="true"
          animate={
            pillState === "live"
              ? { opacity: [1, 0.55, 1], scale: [1, 1.12, 1] }
              : pillState === "checking" || pillState === "reconnecting"
              ? { opacity: [0.35, 1, 0.35] }
              : { opacity: 0.85, scale: 1 }
          }
          transition={
            pillState === "live"
              ? { duration: 2.6, repeat: Infinity, ease: "easeInOut" }
              : pillState === "checking" || pillState === "reconnecting"
              ? { duration: 1.1, repeat: Infinity, ease: "easeInOut" }
              : { duration: 0.2 }
          }
        />
      </div>

      <nav className="rail-nav" aria-label="Console views">
        {NAV.map(([key, label]) => {
          const active = view === key;
          return (
            <motion.button
              key={key}
              type="button"
              className={`rail-nav__link${active ? " is-active" : ""}`}
              aria-current={active ? "page" : undefined}
              whileHover={{ x: 2 }}
              whileTap={{ scale: 0.985 }}
              transition={{ type: "spring", stiffness: 420, damping: 32 }}
              onClick={() => onNav(key)}
            >
              {active && (
                <motion.span
                  className="rail-nav__indicator"
                  layoutId="rail-pill"
                  transition={{ type: "spring", stiffness: 480, damping: 40 }}
                  aria-hidden="true"
                />
              )}
              <span className={`rail-nav__led${active ? " is-on" : ""}`} aria-hidden="true" />
              <span className="rail-nav__label">{label}</span>
              {key === "events" && <span className="nav-badge tabular">{eventsCount}</span>}
              {key === "routes" && <span className="nav-badge tabular">5</span>}
            </motion.button>
          );
        })}
      </nav>

      <div className="rail-controls">
        <motion.button
          className="mode-pill"
          type="button"
          data-mode={pillState}
          whileHover={{ y: -1 }}
          whileTap={{ scale: 0.97 }}
          transition={{ type: "spring", stiffness: 420, damping: 30 }}
          onClick={onModePill}
          aria-label={`Data mode: ${pillText}. Activate to ${mode === "live" ? "switch to demo" : "retry the live backend or switch to demo"}.`}
          title="Live backend vs simulated demo data"
        >
          <span className="mode-pill__dot" aria-hidden="true" />
          <span className="mode-pill__text">{pillText}</span>
        </motion.button>

        <label className="poll-select-wrap">
          <span className="poll-select__label">Poll</span>
          <select className="poll-select" value={pollMs} onChange={(e) => setPollMs(Number(e.target.value))} aria-label="Poll interval">
            <option value={1000}>1s</option>
            <option value={2000}>2s</option>
            <option value={5000}>5s</option>
          </select>
        </label>

        <motion.button
          className="ghost-btn rail-btn"
          type="button"
          whileTap={{ scale: 0.97 }}
          aria-pressed={paused}
          onClick={onTogglePause}
        >
          {paused ? "Resume polling" : "Pause polling"}
        </motion.button>

        <div className="rail-btn-row">
          <motion.button
            className={`icon-button${refreshing ? " is-refreshing" : ""}`}
            type="button"
            style={{ minWidth: 44, minHeight: 44 }}
            whileHover={{ y: -1 }}
            whileTap={{ scale: 0.94 }}
            onClick={onRefresh}
            aria-label="Poll now"
            title="Poll now"
          >
            <svg viewBox="0 0 20 20" aria-hidden="true"><path d="M16 9a6 6 0 0 0-10.2-3.8L4 7M4 4v3h3M4 11a6 6 0 0 0 10.2 3.8L16 13m0 3v-3h-3" /></svg>
          </motion.button>
          <motion.button
            className="icon-button"
            type="button"
            style={{ minWidth: 44, minHeight: 44 }}
            whileHover={{ y: -1 }}
            whileTap={{ scale: 0.94 }}
            onClick={onOpenPalette}
            aria-label="Open command palette (Ctrl+K)"
            title="Command palette (Ctrl+K)"
          >
            <svg viewBox="0 0 20 20" aria-hidden="true"><circle cx="8.5" cy="8.5" r="5.5" /><path d="M12.5 12.5L17 17" /></svg>
          </motion.button>
          <motion.button
            className="icon-button"
            type="button"
            style={{ minWidth: 44, minHeight: 44 }}
            whileHover={{ y: -1 }}
            whileTap={{ scale: 0.94 }}
            onClick={onOpenHelp}
            aria-label="Help and glossary"
            title="Help and glossary"
          >
            <span className="help-glyph" aria-hidden="true">?</span>
          </motion.button>
        </div>

        <motion.button
          className="ghost-btn rail-btn"
          type="button"
          whileTap={{ scale: 0.97 }}
          onClick={() => onFire(25, false)}
          title="Sends 25 clean hits (GET /health and POST /echo), no error probes"
        >
          Fire 25 test hits
        </motion.button>
        <motion.button
          className="primary-btn rail-btn"
          type="button"
          whileHover={{ y: -1 }}
          whileTap={{ scale: 0.97 }}
          onClick={onTest}
        >
          Test route
        </motion.button>
        <motion.button
          className="ghost-btn rail-btn tour-btn"
          type="button"
          whileTap={{ scale: 0.97 }}
          onClick={onStartTour}
          title="Walk through the project step by step"
        >
          Start guided tour
        </motion.button>
      </div>
    </aside>
  );
}

function useFocusTrap(containerRef, active, onEscape) {
  useEffect(() => {
    if (!active) return;
    const el = containerRef.current;
    const prevFocus = document.activeElement;
    const keydown = (e) => {
      if (e.key === "Escape") { onEscape?.(); return; }
      if (e.key !== "Tab" || !el) return;
      const focusables = el.querySelectorAll("button, [href], input, select, textarea, [tabindex]:not([tabindex='-1'])");
      const list = [...focusables].filter((n) => !n.disabled && n.offsetParent !== null);
      if (!list.length) return;
      const first = list[0], last = list[list.length - 1];
      if (e.shiftKey && document.activeElement === first) { e.preventDefault(); last.focus(); }
      else if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
    };
    document.addEventListener("keydown", keydown, true);
    const t = setTimeout(() => containerRef.current?.querySelector("input,button:not([disabled])")?.focus(), 60);
    return () => {
      document.removeEventListener("keydown", keydown, true);
      clearTimeout(t);
      if (prevFocus && typeof prevFocus.focus === "function") prevFocus.focus();
    };
  }, [active, containerRef, onEscape]);
}

export function TesterDrawer({ open, preset, onClose, execute, onTestComplete, onViewInFeed, announce }) {
  const [method, setMethod] = useState("GET");
  const [path, setPath] = useState("/health");
  const [body, setBody] = useState('{"message":"hello iocp"}');
  const [result, setResult] = useState(null);
  const [seq, setSeq] = useState(null);
  const [tab, setTab] = useState("body");
  const [sending, setSending] = useState(false);
  const [copied, setCopied] = useState(false);
  const drawerRef = useRef(null);

  useEffect(() => {
    if (open && preset) {
      setMethod(preset.method || "GET");
      setPath(preset.path || "/health");
      if (preset.body != null) setBody(preset.body);
      setSeq(null);
    }
  }, [open, preset]);

  useFocusTrap(drawerRef, open, onClose);

  async function submit(e) {
    e.preventDefault();
    setSending(true);
    const res = await execute(method, path.trim() || "/", method === "POST" ? body : null, true);
    setResult(res);
    setSending(false);
    announce?.(`Response ${res.status || "failed"} in ${res.duration.toFixed(1)} milliseconds.`);
    const found = onTestComplete ? await onTestComplete(res, path.trim() || "/") : null;
    setSeq(found);
  }

  const presets = [
    ["GET", "/health"], ["GET", "/api/status"], ["GET", "/api/events"], ["POST", "/echo"], ["GET", "/nope"],
  ];

  let bodyText = result?.text || "Nothing sent yet.";
  if (result && bodyText.trim().startsWith("{")) {
    try { bodyText = JSON.stringify(JSON.parse(bodyText), null, 2); } catch { /* raw */ }
  }

  return (
    <AnimatePresence>
      {open && (
        <>
          <motion.div
            className="drawer-backdrop"
            initial={{ opacity: 0 }} animate={{ opacity: 1 }} exit={{ opacity: 0 }}
            transition={{ duration: 0.18 }}
            onClick={onClose}
          />
          <motion.aside
            className="drawer"
            ref={drawerRef}
            role="dialog"
            aria-modal="true"
            aria-label="Request tester"
            initial={{ x: "104%" }} animate={{ x: 0 }} exit={{ x: "104%" }}
            transition={SPRING}
          >
            <div className="drawer__head">
              <div>
                <h2>Request tester</h2>
                <p className="panel-sub">Send a real request, inspect the response</p>
              </div>
              <button className="icon-btn-sm" type="button" onClick={onClose} aria-label="Close request tester">×</button>
            </div>
            <div className="drawer__body">
              <div className="tester-presets">
                {presets.map(([m, p]) => {
                  const isActive = method === m && path === p;
                  return (
                    <motion.button
                      key={p}
                      className={`mini-pill${isActive ? " is-active" : ""}`}
                      type="button"
                      aria-pressed={isActive}
                      style={isActive ? { borderColor: "var(--accent, #2563eb)", fontWeight: 600 } : undefined}
                      whileHover={{ y: -1 }}
                      whileTap={{ scale: 0.95 }}
                      transition={{ type: "spring", stiffness: 450, damping: 28 }}
                      onClick={() => { setMethod(m); setPath(p); }}
                    >
                      {p === "/nope" ? "404 test" : p}
                    </motion.button>
                  );
                })}
              </div>
              <form className="tester-form" onSubmit={submit}>
                <div className="tester-url-row">
                  <select className="control-input tester-method" value={method} onChange={(e) => setMethod(e.target.value)} aria-label="Method">
                    <option value="GET">GET</option>
                    <option value="POST">POST</option>
                    <option value="HEAD">HEAD</option>
                  </select>
                  <input className="control-input tester-path" value={path} onChange={(e) => setPath(e.target.value)} aria-label="Path" />
                  <motion.button className="primary-btn" type="submit" whileTap={{ scale: 0.97 }} disabled={sending}>
                    {sending ? "Sending…" : "Send"}
                  </motion.button>
                </div>
                <div className="form-group">
                  <label htmlFor="tester-body">Request body (POST only)</label>
                  <textarea
                    id="tester-body"
                    className="control-input code-area"
                    rows="3"
                    value={body}
                    disabled={method !== "POST"}
                    onChange={(e) => setBody(e.target.value)}
                    placeholder='{"message":"hello iocp"}'
                  />
                </div>
              </form>
              <div className="tester-response">
                <div className="tester-response__head">
                  <div className="tester-response__meta">
                    <span className={`status-badge ${result ? (result.ok ? "status-badge--ok" : result.status === 404 ? "status-badge--warn" : "status-badge--err") : ""}`}>
                      {result ? `${result.status || "ERR"} ${result.statusText}` : "Ready"}
                    </span>
                    <span className="tabular muted-text">{result ? `${result.duration.toFixed(2)} ms` : "— ms"}</span>
                    <span className="tabular muted-text">{result ? `${result.size} B` : "— B"}</span>
                  </div>
                  <div className="tab-switch" role="tablist" aria-label="Response view">
                    <motion.button
                      className={`tab-btn${tab === "body" ? " is-active" : ""}`}
                      type="button"
                      whileTap={{ scale: 0.96 }}
                      onClick={() => setTab("body")}
                    >
                      Body
                    </motion.button>
                    <motion.button
                      className={`tab-btn${tab === "headers" ? " is-active" : ""}`}
                      type="button"
                      whileTap={{ scale: 0.96 }}
                      onClick={() => setTab("headers")}
                    >
                      Headers
                    </motion.button>
                    {result && (
                      <motion.button
                        className="tab-btn"
                        type="button"
                        whileTap={{ scale: 0.95 }}
                        aria-label="Copy response"
                        onClick={() => {
                          const content = tab === "body" ? bodyText : JSON.stringify(result.headers, null, 2);
                          navigator.clipboard?.writeText(content).then(() => {
                            setCopied(true);
                            setTimeout(() => setCopied(false), 1600);
                          }).catch(() => {});
                        }}
                      >
                        {copied ? "Copied!" : "Copy"}
                      </motion.button>
                    )}
                  </div>
                </div>
                <AnimatePresence mode="wait" initial={false}>
                  <motion.pre
                    key={`${tab}-${result?.duration ?? "idle"}`}
                    className="tester-output"
                    initial={{ opacity: 0, y: 4 }}
                    animate={{ opacity: 1, y: 0 }}
                    exit={{ opacity: 0, y: -4 }}
                    transition={{ duration: 0.16 }}
                  >
                    {tab === "body" ? bodyText : result ? JSON.stringify(result.headers, null, 2) : "No response headers yet."}
                  </motion.pre>
                </AnimatePresence>
                {seq != null && (
                  <button className="ghost-btn ghost-btn--sm" type="button" onClick={() => onViewInFeed?.(seq)}>
                    View event #{seq} in feed →
                  </button>
                )}
              </div>
            </div>
          </motion.aside>
        </>
      )}
    </AnimatePresence>
  );
}

export function CommandPalette({ open, onClose, commands }) {
  const [query, setQuery] = useState("");
  const [index, setIndex] = useState(0);
  const inputRef = useRef(null);

  const items = useMemo(
    () => commands.filter((c) => !query.trim() || `${c.label} ${c.cat}`.toLowerCase().includes(query.trim().toLowerCase())),
    [commands, query]
  );

  useEffect(() => {
    if (open) {
      setQuery("");
      setIndex(0);
      const t = setTimeout(() => inputRef.current?.focus(), 60);
      return () => clearTimeout(t);
    }
  }, [open]);

  useEffect(() => {
    if (!open) return;
    const onKey = (e) => {
      if (e.key === "Escape") { onClose(); }
      else if (e.key === "ArrowDown") { e.preventDefault(); setIndex((i) => (items.length ? (i + 1) % items.length : 0)); }
      else if (e.key === "ArrowUp") { e.preventDefault(); setIndex((i) => (items.length ? (i - 1 + items.length) % items.length : 0)); }
      else if (e.key === "Enter" && items[index]) { const cmd = items[index]; onClose(); cmd.run(); }
    };
    document.addEventListener("keydown", onKey, true);
    return () => document.removeEventListener("keydown", onKey, true);
  }, [open, items, index, onClose]);

  return (
    <AnimatePresence>
      {open && (
        <motion.div
          className="cmd-backdrop"
          initial={{ opacity: 0 }} animate={{ opacity: 1 }} exit={{ opacity: 0 }}
          transition={{ duration: 0.16 }}
          onClick={(e) => { if (e.target === e.currentTarget) onClose(); }}
        >
          <motion.div
            className="cmd-modal"
            role="dialog"
            aria-modal="true"
            aria-label="Command palette"
            initial={{ opacity: 0, y: 12, scale: 0.97 }}
            animate={{ opacity: 1, y: 0, scale: 1 }}
            exit={{ opacity: 0, y: 8, scale: 0.98 }}
            transition={SPRING}
          >
            <div className="cmd-input-wrap">
              <svg viewBox="0 0 20 20" aria-hidden="true"><circle cx="8.5" cy="8.5" r="5.5" /><path d="M12.5 12.5L17 17" /></svg>
              <input
                ref={inputRef}
                type="text"
                value={query}
                onChange={(e) => { setQuery(e.target.value); setIndex(0); }}
                placeholder="Go to a view, fire test hits, open the tester…"
                aria-label="Command search"
              />
              <kbd className="kbd">ESC</kbd>
            </div>
            <div className="cmd-list" role="listbox">
              {items.map((item, i) => (
                <motion.button
                  key={item.label}
                  type="button"
                  className={`cmd-item${i === index ? " is-selected" : ""}`}
                  style={{ minHeight: 44 }}
                  role="option"
                  aria-selected={i === index}
                  whileHover={{ x: 2 }}
                  whileTap={{ scale: 0.99 }}
                  transition={{ type: "spring", stiffness: 450, damping: 32 }}
                  onMouseEnter={() => setIndex(i)}
                  onClick={() => { onClose(); item.run(); }}
                >
                  <span>{item.label}</span>
                  <span className="cmd-item__cat">{item.cat}</span>
                </motion.button>
              ))}
              {!items.length && <p className="muted-text" style={{ padding: "10px 12px" }}>No matching commands.</p>}
            </div>
          </motion.div>
        </motion.div>
      )}
    </AnimatePresence>
  );
}

const GLOSSARY = [
  ["Requests/s, Bytes/s, Errors/s", "Derived live: counter growth between two polls divided by elapsed seconds. Not measured directly by the server."],
  ["Accept depth", "AcceptEx operations pre-posted, waiting for the next connection. Prevents listen-backlog spikes."],
  ["Seq", "Server-side sequence number of a handled request, shown in the event feed. Gaps usually mean dashboard polls are hidden by the filter."],
  ["Workers", "IOCP worker threads (one per logical core by default) that dequeue completions, shown as modules on the front panel."],
  ["Response bytes", "Serialized response size generated by the handler, not proof the client received every byte."],
  ["Latency (p50/p95/p99)", "Browser-measured round-trip time for the load test — network + server, measured by this tab."],
  ["Live vs demo", "LIVE reads this machine's http_server.exe. DEMO is simulated in your browser (GitHub Pages, or when no backend answers) and every figure is labelled as such."],
];

export function HelpPopover({ open, onClose }) {
  const ref = useRef(null);
  useFocusTrap(ref, open, onClose);
  return (
    <AnimatePresence>
      {open && (
        <motion.div
          className="help-popover"
          ref={ref}
          role="dialog"
          aria-modal="true"
          aria-label="Help and glossary"
          initial={{ opacity: 0, y: -8, scale: 0.98 }}
          animate={{ opacity: 1, y: 0, scale: 1 }}
          exit={{ opacity: 0, y: -6, scale: 0.98 }}
          transition={SPRING}
        >
          <div className="help-popover__head">
            <h2>Reading this panel</h2>
            <button className="icon-btn-sm" type="button" onClick={onClose} aria-label="Close help">×</button>
          </div>
          <dl className="glossary">
            {GLOSSARY.map(([term, def]) => (
              <div key={term} className="glossary__item">
                <dt>{term}</dt>
                <dd>{def}</dd>
              </div>
            ))}
          </dl>
        </motion.div>
      )}
    </AnimatePresence>
  );
}

// Small ⓘ button with an accessible explainer popover (metric help, §6).
export function MetricInfo({ label, children }) {
  const [open, setOpen] = useState(false);
  const ref = useRef(null);
  useEffect(() => {
    if (!open) return;
    const onDoc = (e) => { if (ref.current && !ref.current.contains(e.target)) setOpen(false); };
    const onKey = (e) => { if (e.key === "Escape") setOpen(false); };
    document.addEventListener("mousedown", onDoc);
    document.addEventListener("keydown", onKey);
    return () => { document.removeEventListener("mousedown", onDoc); document.removeEventListener("keydown", onKey); };
  }, [open]);
  return (
    <span className="metric-info" ref={ref}>
      <button
        type="button"
        className="metric-info__btn"
        aria-label={`About: ${label}`}
        aria-expanded={open}
        onClick={() => setOpen((o) => !o)}
      >
        i
      </button>
      <AnimatePresence>
        {open && (
          <motion.span
            className="metric-info__pop"
            role="note"
            initial={{ opacity: 0, y: -4 }}
            animate={{ opacity: 1, y: 0 }}
            exit={{ opacity: 0, y: -4 }}
            transition={{ duration: 0.16 }}
          >
            {children}
          </motion.span>
        )}
      </AnimatePresence>
    </span>
  );
}
