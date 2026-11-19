# Startup perf — progress

Branch: `perf/startup-before-show`
Source: Remmona commit `72792bd` (`perf(startup)`), assessed 2026-11-19.

## 2026-11-19

- Scope agreed: port only the findings that apply to a Rust+Qt shell —
  window before blocking bridge work, the no-op status guard, and conditionally
  the netinfo threading and reachability dedupe. Prefetch and the
  QtQuick/WebEngine pre-warm are explicitly excluded (no interpreter import
  graph, no WebEngine, no GIL; see `startup-perf-tasks.md`).
- Assessment facts: `refreshNetwork()` runs in the `MainWindow` constructor
  before `show()`; `networkInfo()` spawns `ip` without a timeout and
  `tailscale` with two sequential 5 s timeouts on the UI thread. The dashboard
  already drops unchanged reachability/session/checking updates
  (`dashboard.cpp:521-532,541-563,576-580`); `applyPalette` does not rebuild
  the sidebar; startup reachability is queued once, not twice.
- Status: plan only. No code changed.

## Baseline (fill in Phase 0)

Connection count: _n_ (`scampi-cli list`).

| scenario | to `show()` | to first paint | notes |
|---|---|---|---|
| warm cache | — | — | |
| cold cache | — | — | |

## After Phase 1

| scenario | to `show()` | to first paint | notes |
|---|---|---|---|
| warm cache | — | — | |
| cold cache | — | — | |
| `ip` stub sleeping 5 s | — | — | constructor must not wait |
