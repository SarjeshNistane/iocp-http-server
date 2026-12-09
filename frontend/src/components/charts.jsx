import { useEffect, useMemo, useRef, useState } from "react";
import { animate, motion } from "framer-motion";

const EASE_OUT = [0.22, 1, 0.36, 1];
const W = 640, H = 210;

// Big figure that glides to each new value (Framer Motion `animate` on update),
// instead of jumping between polls. First mount counts up from 0.
export function AnimatedNumber({ value, format, className, prefix = "" }) {
  const ref = useRef(null);
  const prevRef = useRef(0);
  const fmtRef = useRef(format);
  fmtRef.current = format;
  useEffect(() => {
    const el = ref.current;
    if (!el || !Number.isFinite(value)) return;
    const from = prevRef.current;
    prevRef.current = value;
    if (from === value) { el.textContent = prefix + fmtRef.current(value); return; }
    const controls = animate(from, value, {
      duration: 0.55,
      ease: EASE_OUT,
      onUpdate: (v) => { el.textContent = prefix + fmtRef.current(v); },
    });
    return () => controls.stop();
  }, [value, prefix]);
  return <span ref={ref} className={className}>{prefix}{format(Number.isFinite(value) ? value : 0)}</span>;
}

export function Sparkline({ values, className }) {
  const { line, area } = useMemo(() => {
    const all = values.map((v) => (Number.isFinite(v) ? v : 0));
    if (all.length < 2) return { line: "", area: "" };
    const w = 160, h = 34, max = Math.max(...all) * 1.15 || 1;
    const pts = all.map((v, i) => [(i / (all.length - 1)) * w, h - 3 - (v / max) * (h - 8)]);
    const d = pts.map(([x, y], i) => `${i === 0 ? "M" : "L"}${x.toFixed(1)} ${y.toFixed(1)}`).join(" ");
    return { line: d, area: `${d} L${w} ${h} L0 ${h} Z` };
  }, [values]);
  return (
    <svg className={`mini-spark ${className || ""}`} viewBox="0 0 160 36" preserveAspectRatio="none" aria-hidden="true">
      <path className="mini-spark__area" d={area} />
      <path className="mini-spark__line" d={line} />
    </svg>
  );
}

function clock(ts) {
  return new Date(ts).toLocaleTimeString([], { hour12: false, hour: "2-digit", minute: "2-digit", second: "2-digit" });
}
function metricFmt(metric, v) {
  if (!Number.isFinite(v)) return "—";
  if (metric === "bps" || metric === "bin") return `${v >= 1024 * 1024 ? `${(v / 1048576).toFixed(2)} MB/s` : v >= 1024 ? `${(v / 1024).toFixed(1)} KB/s` : `${Math.round(v)} B/s`}`;
  if (metric === "conn") return `${Math.round(v)} connections`;
  if (metric === "cpu") return `${v.toFixed(1)}% of cores`;
  return metric === "rps" ? `${v < 10 ? v.toFixed(1) : Math.round(v)} req/s` : `${v < 10 ? v.toFixed(1) : Math.round(v)} err/s`;
}
const METRIC_LABEL = { rps: "Requests per second", bps: "Response bytes per second", bin: "Request body bytes per second", eps: "Errors per second", conn: "Active connections", cpu: "Process CPU usage" };

export function TrafficChart({ history, metric }) {
  const [hover, setHover] = useState(null);
  const wrapRef = useRef(null);

  const model = useMemo(() => {
    const vals = history.map((h) => ({ t: h.t, v: Number.isFinite(h[metric]) ? h[metric] : 0 }));
    const max = Math.max(...vals.map((p) => p.v), metric === "bps" ? 1024 : 1) * 1.15;
    const pts = vals.map((p, i) => {
      const x = vals.length === 1 ? W : (i / (vals.length - 1)) * W;
      const y = H - 8 - (Math.min(p.v, max) / max) * (H - 22);
      return [x, y];
    });
    const line = pts.map(([x, y], i) => `${i === 0 ? "M" : "L"}${x.toFixed(1)} ${y.toFixed(1)}`).join(" ");
    return { vals, max, line, area: vals.length > 1 ? `${line} L${W} ${H} L0 ${H} Z` : "" };
  }, [history, metric]);

  const finite = history.map((h) => h[metric]).filter(Number.isFinite);
  const peak = finite.length ? Math.max(...finite) : 0;
  const avg = finite.length ? finite.reduce((a, b) => a + b, 0) / finite.length : 0;
  const lastPt = model.vals[model.vals.length - 1];
  const lastY = lastPt ? H - 8 - (Math.min(lastPt.v, model.max) / model.max) * (H - 22) : -30;
  const hoverPt = hover != null ? model.vals[hover] : null;
  const hoverX = hoverPt && model.vals.length > 1 ? (hover / (model.vals.length - 1)) * W : -30;
  const hoverY = hoverPt ? H - 8 - (Math.min(hoverPt.v, model.max) / model.max) * (H - 22) : -30;

  function pickIndex(clientX) {
    const rect = wrapRef.current?.getBoundingClientRect();
    if (!rect || model.vals.length < 2) return null;
    const ratio = Math.min(1, Math.max(0, (clientX - rect.left) / rect.width));
    return Math.round(ratio * (model.vals.length - 1));
  }

  function onKeyDown(e) {
    if (model.vals.length < 2) return;
    if (e.key === "ArrowRight") { e.preventDefault(); setHover((h) => Math.min(model.vals.length - 1, (h ?? model.vals.length - 1) + 1)); }
    if (e.key === "ArrowLeft") { e.preventDefault(); setHover((h) => Math.max(0, (h ?? model.vals.length - 1) - 1)); }
    if (e.key === "Escape") setHover(null);
  }

  const ariaLabel = `${METRIC_LABEL[metric]} chart. Now ${metricFmt(metric, finite[finite.length - 1])}, peak ${metricFmt(metric, peak)}, average ${metricFmt(metric, avg)}. Use arrow keys to inspect samples.`;

  return (
    <div
      className="chart-wrap"
      ref={wrapRef}
      tabIndex={0}
      role="img"
      aria-label={ariaLabel}
      onMouseMove={(e) => setHover(pickIndex(e.clientX))}
      onMouseLeave={() => setHover(null)}
      onKeyDown={onKeyDown}
      onFocus={() => { if (hover == null && model.vals.length > 1) setHover(model.vals.length - 1); }}
    >
      <svg viewBox={`0 0 ${W} ${H}`} preserveAspectRatio="none" aria-hidden="true">
        <path className="chart-grid" d={`M0 52h${W}M0 104h${W}M0 156h${W}M0 208h${W}`} vectorEffect="non-scaling-stroke" />
        <motion.path
          key={metric}
          className="chart-area"
          data-series={metric}
          d={model.area}
          initial={{ opacity: 0 }}
          animate={{ opacity: 1 }}
          transition={{ duration: 0.6, ease: EASE_OUT }}
        />
        <motion.path
          key={`${metric}-line`}
          className="chart-line"
          data-series={metric}
          d={model.line}
          initial={{ pathLength: 0 }}
          animate={{ pathLength: 1 }}
          transition={{ duration: 0.9, ease: EASE_OUT }}
        />
        {model.vals.length > 1 && (
          <>
            <motion.circle
              className="chart-live-ring"
              data-series={metric}
              r="11"
              cx={W - 2}
              cy={lastY}
              animate={{ scale: [0.4, 1.7], opacity: [0.85, 0] }}
              transition={{ duration: 1.6, repeat: Infinity, ease: "easeOut" }}
              style={{ transformBox: "fill-box", transformOrigin: "center" }}
            />
            <circle className="chart-live-dot" data-series={metric} r="4.5" cx={W - 2} cy={lastY} />
          </>
        )}
        {hoverPt && (
          <>
            <line className="chart-hover-line" x1={hoverX} y1={0} x2={hoverX} y2={H} />
            <circle className="chart-hover-dot" r="4" cx={hoverX} cy={hoverY} />
          </>
        )}
      </svg>
      <div className="chart-tick chart-tick--top tabular">{metricFmt(metric, model.max / 1.15)}</div>
      <div className="chart-tick chart-tick--mid tabular">{metricFmt(metric, model.max / 2.3)}</div>
      <div className="chart-tick chart-tick--bot tabular">0</div>
      {hoverPt && (
        <div className="chart-tooltip tabular" style={{ left: `calc(${(hoverX / W) * 100}% - 60px)`, top: 8 }}>
          {clock(hoverPt.t)} · {metricFmt(metric, hoverPt.v)}
        </div>
      )}
    </div>
  );
}

export function BenchChart({ samples }) {
  const { line, area } = useMemo(() => {
    if (samples.length < 2) return { line: "", area: "" };
    const max = Math.max(...samples) * 1.15 || 1;
    const pts = samples.map((v, i) => [(i / Math.max(1, samples.length - 1)) * 640, 162 - (v / max) * 140]);
    const d = pts.map(([x, y], i) => `${i === 0 ? "M" : "L"}${x.toFixed(1)} ${y.toFixed(1)}`).join(" ");
    return { line: d, area: `${d} L640 170 L0 170 Z` };
  }, [samples]);
  return (
    <svg viewBox="0 0 640 170" preserveAspectRatio="none" role="img" aria-label="Benchmark latency samples chart">
      <path className="chart-grid" d="M0 42h640M0 85h640M0 128h640M0 170h640" vectorEffect="non-scaling-stroke" />
      <path className="chart-area chart-area--bench" d={area} />
      <path className="chart-line chart-line--bench" d={line} />
    </svg>
  );
}
