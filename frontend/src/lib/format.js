export const num = (n) => (Number.isFinite(n) ? Math.round(n).toLocaleString() : "—");

export function fmtBytes(b) {
  if (!Number.isFinite(b)) return "—";
  if (b < 1024) return `${Math.round(b)} B`;
  if (b < 1024 ** 2) return `${(b / 1024).toFixed(1)} KB`;
  if (b < 1024 ** 3) return `${(b / 1024 ** 2).toFixed(2)} MB`;
  return `${(b / 1024 ** 3).toFixed(2)} GB`;
}

export function fmtRate(v, unit = "") {
  if (!Number.isFinite(v)) return "—";
  return `${v < 10 ? v.toFixed(1) : Math.round(v)}${unit}`;
}

export function clock(ts) {
  return new Date(ts).toLocaleTimeString([], { hour12: false, hour: "2-digit", minute: "2-digit", second: "2-digit" });
}

export function hms(ms) {
  const s = Math.max(0, Math.floor(ms / 1000));
  const p = (x) => String(x).padStart(2, "0");
  return `${p(Math.floor(s / 3600))}:${p(Math.floor((s % 3600) / 60))}:${p(s % 60)}`;
}

export function statusClass(code) {
  return code >= 200 && code < 300 ? "status-badge--ok" : code >= 400 && code < 500 ? "status-badge--warn" : code >= 400 ? "status-badge--err" : "";
}
