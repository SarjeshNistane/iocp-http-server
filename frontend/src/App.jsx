import { useCallback, useEffect, useRef, useState } from "react";
import { AnimatePresence, motion } from "framer-motion";
import { useServer, POLL_PATHS } from "./lib/useServer.js";
import { TopBar, IconRail, TesterDrawer, CommandPalette, HelpPopover } from "./components/Chrome.jsx";
import { HomeView } from "./components/Rack.jsx";
import { EventsView, RoutesView, BenchmarkView, ArchitectureView, PerformanceView } from "./components/Views.jsx";
import { ProjectView, DocsView, TourOverlay, TOUR_STEPS } from "./components/Showcase.jsx";

const VIEW_LABELS = { overview: "overview", project: "project", events: "event feed", routes: "routes", benchmark: "load test", performance: "performance", architecture: "system map", docs: "docs" };
const PAGE_THEME = {
  overview: "velocity",
  performance: "sage",
  benchmark: "indigo",
  events: "crimson",
  routes: "crimson",
  architecture: "indigo",
  project: "mint",
  docs: "mint",
};
const EASE_OUT = [0.22, 1, 0.36, 1];

export default function App() {
  const [view, setView] = useState(() => {
    const h = location.hash.replace("#", "");
    return VIEW_LABELS[h] ? h : "overview";
  });
  const [announceMsg, setAnnounceMsg] = useState("");
  const announce = useCallback((msg) => setAnnounceMsg(msg), []);

  const server = useServer({ onAnnounce: announce });
  const { mode, connState, pollMs, setPollMs, paused, setPaused, status, history: hist, events, lastPollMs } = server;

  const [metric, setMetric] = useState("rps");
  const [hidePolls, setHidePolls] = useState(true);
  const [feedPaused, setFeedPaused] = useState(false);
  const pausedAtSeqRef = useRef(0);
  const [testerOpen, setTesterOpen] = useState(false);
  const [testerPreset, setTesterPreset] = useState(null);
  const [paletteOpen, setPaletteOpen] = useState(false);
  const [helpOpen, setHelpOpen] = useState(false);
  const [refreshing, setRefreshing] = useState(false);
  const [highlightSeq, setHighlightSeq] = useState(null);
  const [tourIdx, setTourIdx] = useState(null);
  const sessionStartRef = useRef(Date.now());
  const maxSeqRef = useRef(0);
  useEffect(() => {
    for (const e of events) if (e.seq > maxSeqRef.current) maxSeqRef.current = e.seq;
  }, [events]);

  const bufferedCount = feedPaused
    ? events.filter((e) => e.seq > pausedAtSeqRef.current && (!hidePolls || !POLL_PATHS.has(e.target))).length
    : 0;

  const switchView = useCallback((name) => {
    const target = VIEW_LABELS[name] ? name : "overview";
    setView(target);
    if (location.hash !== `#${target}`) window.history.replaceState(null, "", `#${target}`);
    announce(`View: ${VIEW_LABELS[target]}.`);
  }, [announce]);

  useEffect(() => {
    const onHash = () => {
      const h = location.hash.replace("#", "");
      if (VIEW_LABELS[h]) setView(h);
    };
    window.addEventListener("hashchange", onHash);
    return () => window.removeEventListener("hashchange", onHash);
  }, []);

  const openTester = useCallback((method = "GET", path = "/health", body = null) => {
    setTesterPreset({ method, path, body });
    setTesterOpen(true);
  }, []);

  const handleRefresh = useCallback(async () => {
    setRefreshing(true);
    await server.pollNow(true);
    setTimeout(() => setRefreshing(false), 400);
  }, [server]);

  const handleModePill = useCallback(async () => {
    if (mode === "live") server.switchModeManual("demo");
    else await server.detectMode();
    setTimeout(() => server.pollNow(true), 30);
  }, [mode, server]);

  const handleTestComplete = useCallback(async (res, path) => {
    await server.pollNow(true);
    await new Promise((r) => setTimeout(r, 80));
    return server.findLatestEvent(path, res.status || null);
  }, [server]);

  const viewInFeed = useCallback((seq) => {
    setHighlightSeq(seq);
    setTesterOpen(false);
    setFeedPaused(false);
    switchView("events");
  }, [switchView]);

  function toggleFeedPause() {
    if (!feedPaused) {
      pausedAtSeqRef.current = maxSeqRef.current;
      setFeedPaused(true);
    } else {
      setFeedPaused(false);
    }
  }

  function exportCsv() {
    const rows = [["seq", "timestampMs", "time", "method", "target", "status", "requestBodyBytes", "responseBytes"]];
    for (const e of events) {
      rows.push([e.seq, e.timestampMs, new Date(e.timestampMs).toISOString(), e.method, e.target, e.status, e.requestBodyBytes, e.responseBytes]);
    }
    const csv = rows.map((r) => r.map((v) => `"${String(v).replaceAll('"', '""')}"`).join(",")).join("\n");
    const url = URL.createObjectURL(new Blob([csv], { type: "text/csv" }));
    const a = document.createElement("a");
    a.href = url;
    a.download = "iocp-events.csv";
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }

  const commands = [
    { label: "Go to overview", cat: "view", run: () => switchView("overview") },
    { label: "Go to event feed", cat: "view", run: () => switchView("events") },
    { label: "Go to routes", cat: "view", run: () => switchView("routes") },
    { label: "Go to load test", cat: "view", run: () => switchView("benchmark") },
    { label: "Go to system map", cat: "view", run: () => switchView("architecture") },
    { label: "Fire 25 test hits at the server", cat: "traffic", run: () => { server.fireHits(25, false); } },
    { label: "Open request tester (POST /echo)", cat: "tester", run: () => openTester("POST", "/echo", '{"hello":"iocp"}') },
    { label: "Run 100-request load burst", cat: "benchmark", run: () => { switchView("benchmark"); } },
    { label: "Explain this panel (help)", cat: "help", run: () => setHelpOpen(true) },
    { label: "Toggle live / demo mode", cat: "mode", run: () => { handleModePill(); } },
  ];

  useEffect(() => {
    const onKey = (e) => {
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k") {
        e.preventDefault();
        setPaletteOpen((o) => !o);
      }
    };
    document.addEventListener("keydown", onKey);
    return () => document.removeEventListener("keydown", onKey);
  }, []);

  const startTour = useCallback(() => {
    setTourIdx(0);
    const first = TOUR_STEPS[0];
    setView(first.view);
    if (location.hash !== `#${first.view}`) window.history.replaceState(null, "", `#${first.view}`);
    announce("Guided tour started.");
  }, [announce]);

  // Tour step driver: navigate to the step's view, then spotlight its target.
  useEffect(() => {
    if (tourIdx == null) return;
    const step = TOUR_STEPS[tourIdx];
    if (!step) return;
    setView((cur) => {
      if (cur !== step.view) {
        if (location.hash !== `#${step.view}`) window.history.replaceState(null, "", `#${step.view}`);
        return step.view;
      }
      return cur;
    });
    const t = setTimeout(() => {
      document.querySelectorAll(".tour-highlight").forEach((el) => el.classList.remove("tour-highlight"));
      const el = document.querySelector(step.target);
      el?.classList.add("tour-highlight");
      el?.scrollIntoView({ block: "center", behavior: "smooth" });
    }, 480);
    return () => {
      clearTimeout(t);
      document.querySelectorAll(".tour-highlight").forEach((el) => el.classList.remove("tour-highlight"));
    };
  }, [tourIdx]);

  useEffect(() => {
    if (tourIdx == null) return;
    const onKey = (e) => {
      if (e.key === "Escape") setTourIdx(null);
      else if (e.key === "ArrowRight") setTourIdx((i) => Math.min(TOUR_STEPS.length - 1, i + 1));
      else if (e.key === "ArrowLeft") setTourIdx((i) => Math.max(0, i - 1));
    };
    document.addEventListener("keydown", onKey);
    return () => document.removeEventListener("keydown", onKey);
  }, [tourIdx]);

  const visibleEvents = feedPaused ? events.filter((e) => e.seq <= pausedAtSeqRef.current) : events;

  return (
    <div className="app-shell" data-page-theme={PAGE_THEME[view] || "velocity"}>
      <a className="skip-link" href="#main">Skip to content</a>

      <TopBar
        view={view}
        onNav={switchView}
        mode={mode}
        connState={connState}
        onModePill={handleModePill}
        onRefresh={handleRefresh}
        refreshing={refreshing}
        onTest={() => openTester("GET", "/api/status")}
        onOpenPalette={() => setPaletteOpen(true)}
        eventsCount={visibleEvents.length}
      />

      <div className="shell-body">
        <IconRail
          view={view}
          onNav={switchView}
          pollMs={pollMs}
          setPollMs={setPollMs}
          paused={paused}
          onTogglePause={() => { setPaused(!paused); announce(!paused ? "Polling paused." : "Polling resumed."); }}
          onOpenHelp={() => setHelpOpen(true)}
          eventsCount={visibleEvents.length}
          onStartTour={startTour}
        />

        <main className="main-content" id="main">
        <AnimatePresence mode="wait" initial={false}>
          <motion.div
            key={view}
            initial={{ opacity: 0, y: 12 }}
            animate={{ opacity: 1, y: 0 }}
            exit={{ opacity: 0, y: -10 }}
            transition={{ duration: 0.18, ease: EASE_OUT }}
          >
            {view === "overview" && (
              <HomeView
                mode={mode} connState={connState} status={status} history={hist} events={visibleEvents} connections={server.connections}
                lastPollMs={lastPollMs} cores={server.cores}
                hidePolls={hidePolls} setHidePolls={setHidePolls}
                onNav={switchView} onFire={server.fireHits}
                metric={metric} setMetric={setMetric}
                sessionStart={sessionStartRef.current}
              />
            )}
            {view === "events" && (
              <EventsView
                events={visibleEvents} mode={mode}
                hidePolls={hidePolls} setHidePolls={setHidePolls}
                feedPaused={feedPaused} onToggleFeedPause={toggleFeedPause} bufferedCount={bufferedCount}
                onFire={server.fireHits} highlightSeq={highlightSeq} onExport={exportCsv} announce={announce}
              />
            )}
            {view === "routes" && (
              <RoutesView
                status={status} browserTests={server.browserTests}
                onTest={(m, p, b) => openTester(m, p, b)}
                onOpenCustom={() => openTester("GET", "/api/status")}
              />
            )}
            {view === "benchmark" && (
              <BenchmarkView mode={mode} execute={server.execute} pollNow={server.pollNow} announce={announce} />
            )}
            {view === "architecture" && (
              <ArchitectureView
                execute={server.execute} pollNow={server.pollNow} onViewInFeed={viewInFeed} announce={announce}
                findEvent={server.findLatestEventObj} workerCount={status?.server.workerCount}
              />
            )}
            {view === "project" && (
              <ProjectView onNav={switchView} onStartTour={startTour} />
            )}
            {view === "performance" && (
              <PerformanceView status={status} history={hist} mode={mode} />
            )}
            {view === "docs" && (
              <DocsView onNav={switchView} />
            )}
          </motion.div>
        </AnimatePresence>

        <footer className="page-footer tabular">
          <span>IOCP·8080 · C++20 / WinSock2 / IOCP</span>
          <span>{mode === "demo" ? "demo mode · all values generated in the browser" : connState === "reconnecting" ? "backend unreachable · showing last known data" : "live · browser-measured latency, server-reported counters"}</span>
        </footer>
      </main>
      </div>

      <TesterDrawer
        open={testerOpen}
        preset={testerPreset}
        onClose={() => setTesterOpen(false)}
        execute={server.execute}
        onTestComplete={handleTestComplete}
        onViewInFeed={viewInFeed}
        announce={announce}
      />
      <CommandPalette open={paletteOpen} onClose={() => setPaletteOpen(false)} commands={commands} />
      <HelpPopover open={helpOpen} onClose={() => setHelpOpen(false)} />

      <AnimatePresence>
        {tourIdx != null && (
          <TourOverlay
            key="tour"
            step={TOUR_STEPS[tourIdx]}
            index={tourIdx}
            total={TOUR_STEPS.length}
            onNext={() => setTourIdx((i) => Math.min(TOUR_STEPS.length - 1, i + 1))}
            onPrev={() => setTourIdx((i) => Math.max(0, i - 1))}
            onExit={() => { setTourIdx(null); announce("Tour ended."); }}
          />
        )}
      </AnimatePresence>

      <div className="sr-only" aria-live="polite" role="status">{announceMsg}</div>
    </div>
  );
}
