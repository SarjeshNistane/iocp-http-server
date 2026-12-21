// Transport layer: real fetch against the C++ backend, plus the demo engine
// that simulates the same payloads when no backend is reachable (GitHub Pages).
// Demo values are always labelled simulated in the UI.

// Optional remote C++ backend URL (e.g., Render Linux epoll deployment).
// Priority: ?backend=https://... URL parameter -> VITE_BACKEND_URL env var -> same-origin ("").
export function getBackendBase() {
  try {
    const param = new URLSearchParams(window.location.search).get("backend");
    if (param && /^https?:\/\//i.test(param)) {
      return param.replace(/\/+$/, "");
    }
  } catch { /* ignore */ }
  const envUrl = import.meta.env?.VITE_BACKEND_URL;
  if (typeof envUrl === "string" && /^https?:\/\//i.test(envUrl)) {
    return envUrl.replace(/\/+$/, "");
  }
  return "";
}

export async function realRequest(method, path, body = null) {
  const base = getBackendBase();
  const url = path.startsWith("/") ? `${base}${path}` : path;
  const started = performance.now();
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 4500);
  try {
    const res = await fetch(url, {
      method,
      body: method === "POST" ? (body ?? "") : undefined,
      cache: "no-store",
      signal: ctrl.signal,
    });
    const text = method === "HEAD" ? "" : await res.text();
    const headers = {};
    res.headers.forEach((v, k) => { headers[k] = v; });
    return {
      ok: res.ok,
      status: res.status,
      statusText: res.statusText || (res.ok ? "OK" : "Error"),
      text,
      headers,
      duration: Math.max(0.2, performance.now() - started),
      size: new Blob([text]).size,
    };
  } finally {
    clearTimeout(timer);
  }
}

export function createDemoState(cores) {
  return {
    startedAtMs: Date.now() - 1000 * 60 * 23 - 14000,
    seq: 0,
    connections: 9,
    counters: { requests: 1284, errorResponses: 17, requestBodyBytes: 84210, responseBytesGenerated: 462000 },
    byRoute: { "/health": 402, "/api/status": 388, "/": 121, "/echo": 240, "/api/events": 133 },
    byStatus: { "200": 1267, "404": 15, "501": 2 },
    cpuTimeMs: 48200,
    ws: 7200000, peakWs: 9800000, priv: 2100000, handles: 141, threads: cores + 4,
  };
}

export function demoResponse(demo, method, path, body, eventsSnapshot) {
  const duration = 0.4 + Math.random() * 1.6;
  let status = 200, statusText = "OK", text = "", type = "application/json; charset=utf-8";
  if (path === "/health" && (method === "GET" || method === "HEAD")) {
    text = method === "HEAD" ? "" : JSON.stringify({ status: "ok" }, null, 2);
  } else if (path === "/api/status" && method === "GET") {
    text = JSON.stringify({ status: "ok", metrics: demo.counters }, null, 2);
  } else if (path === "/api/events" && method === "GET") {
    text = JSON.stringify({ status: "ok", events: eventsSnapshot.slice(0, 5) }, null, 2);
  } else if (path === "/echo" && method === "POST") {
    type = "application/octet-stream"; text = body || "";
  } else if (path === "/" && method === "GET") {
    type = "text/html; charset=utf-8"; text = "<!doctype html><!-- demo root -->";
  } else if (["/health", "/api/status", "/api/events", "/echo", "/"].includes(path)) {
    status = 501; statusText = "Not Implemented";
    text = JSON.stringify({ error: `${method} not implemented for ${path}` }, null, 2);
  } else {
    status = 404; statusText = "Not Found";
    text = JSON.stringify({ error: "Route not found", path }, null, 2);
  }
  return {
    ok: status >= 200 && status < 300, status, statusText, text,
    headers: { "content-type": type, server: "demo-simulator", "x-demo-mode": "simulated" },
    duration, size: new Blob([text]).size,
  };
}

// Advance the simulated server by one poll interval; pushEvent receives each
// generated request event. Returns a /api/status-shaped payload.
export function demoTick(demo, pollMs, cores, pushEvent) {
  const scaled = pollMs / 1000;
  const burst = Math.random() < 0.1 ? Math.round((10 + Math.random() * 40) * scaled) : 0;
  const reqs = Math.max(0, Math.round((1 + Math.random() * 5) * scaled)) + burst;
  demo.counters.requests += reqs;
  demo.counters.responseBytesGenerated += reqs * (170 + Math.round(Math.random() * 800));
  demo.counters.requestBodyBytes += Math.round(Math.random() * 300 * scaled);
  if (Math.random() < 0.07) demo.counters.errorResponses += 1;
  demo.connections = Math.max(2, Math.min(64, demo.connections + Math.round((Math.random() - 0.46) * 5) + (burst ? 6 : 0)));
  demo.cpuTimeMs += Math.round((20 + Math.random() * 90 + burst * 2) * scaled);
  demo.ws = Math.max(5500000, Math.min(16000000, demo.ws + Math.round((Math.random() - 0.5) * 400000)));
  demo.peakWs = Math.max(demo.peakWs, demo.ws);
  demo.priv = Math.max(1600000, Math.min(4200000, demo.priv + Math.round((Math.random() - 0.5) * 120000)));
  demo.handles = Math.max(120, Math.min(210, demo.handles + Math.round((Math.random() - 0.5) * 4)));
  demo.threads = Math.max(cores + 2, Math.min(cores + 9, demo.threads + (Math.random() < 0.2 ? (Math.random() < 0.5 ? -1 : 1) : 0)));

  const paths = [["GET", "/health"], ["GET", "/health"], ["POST", "/echo"], ["GET", "/"], ["GET", "/missing"]];
  const nEvents = Math.min(4, Math.round(Math.random() * 3 * scaled) + (burst ? 3 : 0));
  for (let i = 0; i < nEvents; i++) {
    const [m, p] = paths[Math.floor(Math.random() * paths.length)];
    pushEvent(m, p, p === "/missing" ? 404 : 200, m === "POST" ? 40 + Math.round(Math.random() * 400) : 0, 120 + Math.round(Math.random() * 900));
  }

  const demoWorkers = Math.max(4, Math.min(64, cores * 2));
  const demoAppWorkers = Math.max(2, Math.min(32, cores));
  const totalReqs = demo.counters.requests;
  return {
    status: "ok",
    activeConnections: demo.connections,
    server: { pid: 0, bindAddress: "127.0.0.1", port: 8080, workerCount: demoWorkers, acceptDepth: Math.min(1024, demoWorkers * 4), uptimeMs: Date.now() - demo.startedAtMs, startedAtMs: demo.startedAtMs },
    process: { cpuTimeMs: demo.cpuTimeMs, workingSetBytes: demo.ws, privateBytes: demo.priv, peakWorkingSetBytes: demo.peakWs, handleCount: demo.handles, threadCount: demo.threads },
    iocp: {
      workerCount: demoWorkers,
      acceptDepth: Math.min(1024, demoWorkers * 4),
      completedOperations: totalReqs * 2 + demo.connections,
      pendingOperations: demo.connections + 4,
      pendingReceives: Math.max(1, Math.min(demo.connections, 6)),
      pendingSends: Math.floor(Math.random() * 2),
    },
    executor: {
      workerCount: demoAppWorkers,
      activeWorkers: Math.min(demoAppWorkers, Math.floor(Math.random() * (burst ? 4 : 2))),
      queueSize: burst ? Math.floor(Math.random() * 12) : 0,
      queueCapacity: 1024,
      submittedTasks: totalReqs,
      completedTasks: totalReqs,
      rejectedTasks: 0,
      canceledTasks: 0,
      avgQueueWaitUs: 12 + Math.floor(Math.random() * 18),
      avgTaskDurationUs: 45 + Math.floor(Math.random() * 60),
    },
    limits: {
      maxConnections: 4096,
      idleTimeoutMs: 30000,
      headerTimeoutMs: 10000,
      bodyTimeoutMs: 30000,
      maxRequestLineBytes: 8192,
      maxHeaderBytes: 16384,
      maxBodyBytes: 1048576,
    },
    metrics: {
      requests: totalReqs, errorResponses: demo.counters.errorResponses,
      requestBodyBytes: demo.counters.requestBodyBytes, responseBytesGenerated: demo.counters.responseBytesGenerated,
      bytesReceived: demo.counters.requestBodyBytes + totalReqs * 92,
      bytesSent: demo.counters.responseBytesGenerated,
      acceptedConnections: Math.max(demo.connections, Math.round(totalReqs / 12)),
      connectionsRejected: 0,
      timeoutDisconnects: 0,
      routeTrackingDropped: 0,
      latencyUs: { avg: 58, p50: 44, p95: 132, p99: 218, samples: Math.min(512, totalReqs) },
      requestsByRoute: { ...demo.byRoute }, responsesByStatus: { ...demo.byStatus },
    },
  };
}
