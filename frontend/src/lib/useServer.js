import { useCallback, useEffect, useRef, useState } from "react";
import { createDemoState, demoResponse, demoTick, realRequest } from "./api.js";

const CORES = navigator.hardwareConcurrency || 4;
export const POLL_PATHS = new Set(["/api/status", "/api/events", "/api/connections"]);

// Central data hook: mode detection (live/demo), 1s polling with derived
// rates, server event feed, request execution used by tester/benchmark/trace.
// A mid-session poll failure must NOT silently flip to demo — it enters a
// visible "reconnecting" state and keeps retrying (critique F3).
export function useServer({ onAnnounce } = {}) {
  const [mode, setMode] = useState("checking"); // checking | live | demo
  const [connState, setConnState] = useState("ok"); // ok | reconnecting
  const [pollMs, setPollMs] = useState(1000);
  const [paused, setPaused] = useState(false);
  const [status, setStatus] = useState(null);
  const [history, setHistory] = useState([]);
  const [events, setEvents] = useState([]);
  const [connections, setConnections] = useState([]);
  const [lastPollMs, setLastPollMs] = useState(null);
  const [browserTests, setBrowserTests] = useState({});

  const modeRef = useRef(mode);
  modeRef.current = mode;
  const eventsRef = useRef(events);
  eventsRef.current = events;
  const demoRef = useRef(null);
  if (!demoRef.current) demoRef.current = createDemoState(CORES);
  const demoConnsRef = useRef([]);
  const prevRef = useRef(null);
  const failuresRef = useRef(0);
  const inFlightRef = useRef(false);
  const announceRef = useRef(onAnnounce);
  announceRef.current = onAnnounce;

  const pushEvent = useCallback((method, target, statusCode, reqBytes, respBytes) => {
    const demo = demoRef.current;
    const ev = { seq: ++demo.seq, timestampMs: Date.now(), method, target, status: statusCode, requestBodyBytes: reqBytes, responseBytes: respBytes };
    demo.byRoute[target] = (demo.byRoute[target] || 0) + 1;
    demo.byStatus[String(statusCode)] = (demo.byStatus[String(statusCode)] || 0) + 1;
    setEvents((prev) => [ev, ...prev.filter((e) => e.seq !== ev.seq)].slice(0, 120));
    return ev;
  }, []);

  const applyStatus = useCallback((data, now) => {
    const m = data.metrics, p = data.process;
    const prev = prevRef.current;
    let sample = { t: now, rps: NaN, bps: NaN, bin: NaN, eps: NaN, conn: data.activeConnections, cpu: NaN };
    if (prev && now - prev.t > 200 && now - prev.t < 15000) {
      const dt = (now - prev.t) / 1000;
      sample.rps = Math.max(0, (m.requests - prev.requests) / dt);
      sample.bps = Math.max(0, (m.responseBytesGenerated - prev.responseBytes) / dt);
      sample.bin = Math.max(0, (m.requestBodyBytes - prev.reqBody) / dt);
      sample.eps = Math.max(0, (m.errorResponses - prev.errors) / dt);
      sample.cpu = Math.max(0, ((p.cpuTimeMs - prev.cpuMs) / 1000 / dt / CORES) * 100);
    }
    prevRef.current = { t: now, requests: m.requests, responseBytes: m.responseBytesGenerated, reqBody: m.requestBodyBytes, errors: m.errorResponses, cpuMs: p.cpuTimeMs };
    setHistory((h) => [...h.slice(-89), sample]);
    setStatus(data);
  }, []);

  const fetchConnectionsLive = useCallback(async () => {
    try {
      const res = await realRequest("GET", "/api/connections");
      if (!res.ok) return;
      const data = JSON.parse(res.text);
      if (data && Array.isArray(data.connections)) setConnections(data.connections);
    } catch { /* next poll retries */ }
  }, []);

  const fetchEventsLive = useCallback(async () => {
    try {
      const res = await realRequest("GET", "/api/events");
      if (!res.ok) return;
      const data = JSON.parse(res.text);
      if (data && Array.isArray(data.events)) {
        setEvents(data.events.filter((e) => Number.isFinite(e.seq) && typeof e.target === "string"));
      }
    } catch { /* next poll retries */ }
  }, []);

  const pollNow = useCallback(async (manual = false) => {
    if (inFlightRef.current || modeRef.current === "checking") return;
    if (document.hidden && !manual) return;
    inFlightRef.current = true;
    try {
      if (modeRef.current === "live") {
        const t0 = performance.now();
        const [statusRes] = await Promise.all([
          realRequest("GET", "/api/status"),
          fetchEventsLive(),
          fetchConnectionsLive(),
        ]);
        setLastPollMs(performance.now() - t0);
        if (!statusRes.ok) throw new Error("status not ok");
        const data = JSON.parse(statusRes.text);
        if (!data || !data.metrics || !data.server || !data.process) throw new Error("bad status payload");
        failuresRef.current = 0;
        setConnState((c) => {
          if (c === "reconnecting") announceRef.current?.("Live backend reconnected.");
          return "ok";
        });
        applyStatus(data, Date.now());
      } else if (modeRef.current === "demo") {
        setLastPollMs(0.4 + Math.random() * 1.4);
        // Simulated live sockets so the panel works without a backend.
        const dcs = demoConnsRef.current;
        const mkPeer = () => ({
          remoteEndpoint: `127.0.0.1:${51000 + Math.floor(Math.random() * 900)}`,
          createdTs: Date.now() - Math.floor(Math.random() * 20000),
          requestsServed: 1 + Math.floor(Math.random() * 9),
          bytesIn: Math.round(200 + Math.random() * 4000),
          bytesOut: Math.round(500 + Math.random() * 9000),
        });
        if (!dcs.length) dcs.push(mkPeer(), mkPeer());
        for (const c of dcs) {
          c.bytesIn += Math.round(Math.random() * 400);
          c.bytesOut += Math.round(Math.random() * 900);
          if (Math.random() < 0.5) c.requestsServed += 1;
        }
        if (Math.random() < 0.15 && dcs.length < 5) dcs.push(mkPeer());
        if (Math.random() < 0.1 && dcs.length > 2) dcs.shift();
        setConnections(dcs.map((c) => ({ ...c, ageMs: Math.max(0, Date.now() - c.createdTs) })));
        if (eventsRef.current.length === 0) {
          pushEvent("GET", "/health", 200, 0, 220);
          pushEvent("POST", "/echo", 200, 38, 240);
          pushEvent("GET", "/", 200, 0, 500);
        }
        applyStatus(demoTick(demoRef.current, pollMs, CORES, pushEvent), Date.now());
      }
    } catch (err) {
      console.warn("[iocp-console] poll failed:", String(err));
      if (modeRef.current === "live" && failuresRef.current === 0) {
        failuresRef.current += 1;
        setConnState("reconnecting");
        announceRef.current?.("Live backend unreachable. Showing last known data and retrying.");
      } else if (modeRef.current === "live") {
        failuresRef.current += 1;
      }
    } finally {
      inFlightRef.current = false;
    }
  }, [applyStatus, fetchEventsLive, fetchConnectionsLive, pollMs, pushEvent]);

  const detectMode = useCallback(async () => {
    setMode("checking");
    let live = false;
    try {
      const res = await realRequest("GET", "/health");
      live = Boolean(res.ok && JSON.parse(res.text).status === "ok");
    } catch (err) {
      console.warn("[iocp-console] live probe failed:", String(err));
    }
    prevRef.current = null;
    setHistory([]);
    setEvents([]);
    setStatus(null);
    failuresRef.current = 0;
    setConnState("ok");
    setMode(live ? "live" : "demo");
    announceRef.current?.(live ? "Connected to the live C++ backend." : "No backend reachable. Demo mode with simulated data.");
  }, []);

  const switchModeManual = useCallback((to) => {
    if (to === modeRef.current) return;
    prevRef.current = null;
    setHistory([]);
    setEvents([]);
    setStatus(null);
    failuresRef.current = 0;
    setConnState("ok");
    setMode(to);
    announceRef.current?.(to === "live" ? "Switched to live backend data." : "Switched to demo mode. Values are simulated.");
  }, []);

  const execute = useCallback(async (method, path, body = null, record = true) => {
    let result;
    if (modeRef.current === "live") {
      try {
        result = await realRequest(method, path, body);
      } catch {
        result = { ok: false, status: 0, statusText: "UNREACHABLE", text: "Couldn't reach the server. Is http_server.exe running?\nTry: curl http://127.0.0.1:8080" + path, headers: {}, duration: 0, size: 0 };
      }
    } else {
      result = demoResponse(demoRef.current, method, path, body, eventsRef.current);
      await new Promise((r) => setTimeout(r, Math.min(24, result.duration * 6)));
      pushEvent(method, path, result.status, (body || "").length, result.size + 110);
    }
    if (record) {
      setBrowserTests((prev) => {
        const rec = prev[path] || { hits: 0, avgMs: 0, lastStatus: null };
        rec.avgMs = rec.hits === 0 ? result.duration : (rec.avgMs * rec.hits + result.duration) / (rec.hits + 1);
        rec.hits += 1;
        rec.lastStatus = result.status;
        return { ...prev, [path]: rec };
      });
    }
    return result;
  }, [pushEvent]);

  // Clean hits only (2xx routes); include404 is opt-in and disclosed in the UI.
  const fireHits = useCallback(async (n = 25, include404 = false) => {
    for (let i = 0; i < n; i += 5) {
      const batch = [];
      for (let j = i; j < Math.min(n, i + 5); j++) {
        if (j % 5 === 3) batch.push(execute("POST", "/echo", JSON.stringify({ hit: j, at: new Date().toISOString() })));
        else batch.push(execute("GET", "/health"));
      }
      await Promise.all(batch);
    }
    if (include404) await execute("GET", "/missing-probe");
    await pollNow(true);
  }, [execute, pollNow]);

  const findLatestEvent = useCallback((target, statusCode) => {
    const ev = eventsRef.current.find((e) => e.target === target && (statusCode == null || e.status === statusCode));
    return ev ? ev.seq : null;
  }, []);

  const findLatestEventObj = useCallback((target, statusCode) => {
    return eventsRef.current.find((e) => e.target === target && (statusCode == null || e.status === statusCode)) ?? null;
  }, []);

  useEffect(() => {
    let cancelled = false;
    (async () => {
      await detectMode();
      if (!cancelled) pollNow(true);
    })();
    return () => { cancelled = true; };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    if (paused || mode === "checking") return;
    const id = setInterval(() => pollNow(false), pollMs);
    return () => clearInterval(id);
  }, [paused, pollMs, mode, pollNow]);

  useEffect(() => { prevRef.current = null; }, [pollMs]);

  return {
    mode, connState, pollMs, setPollMs, paused, setPaused,
    status, history, events, connections, lastPollMs, browserTests,
    pollNow, execute, fireHits, detectMode, switchModeManual, findLatestEvent, findLatestEventObj,
    cores: CORES,
  };
}
