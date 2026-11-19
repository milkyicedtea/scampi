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

## 2026-11-19 (second review, with measurements)

- Measured (`scampi --smoke-test`, offscreen, empty DB, temp XDG dirs, warm):
  ~150 ms to exit; ~40 ms of it before `MainWindow` (`--terminal-smoke-test`
  baseline); `networkInfo()` ~10 ms (strace: `ip -j addr` at 190.5 ms,
  `tailscaled.sock` connect at 200.9 ms). With an `ip` stub sleeping 2 s the
  run takes 4.2 s (two sequential unbounded calls). On this machine `ip` takes
  4–21 ms and `tailscale status --json` 19–237 ms (CLI; the app uses the local
  socket first).
- Corrections to the first plan:
  - `ip` has no timeout, so the pre-show worst case is unbounded, not ~10 s.
  - `QTimer::singleShot(0)` does not guarantee a painted frame first (it can
    run before the compositor's first frame callback), and `refreshNetwork()`
    also blocks the UI every 10 s and on `ip monitor` bursts. The old
    Phase 1 + conditional Phase 3 are merged into an unconditional Phase 2:
    a single coalesced `QtConcurrent` worker.
  - Phase 0 instrumentation at `show()`/first paint alone cannot decide
    anything: network info is ~10 ms warm; the rest of the ~110 ms is inside
    the constructor (~55 ms of CPU between font loads during widget
    construction). Checkpoints now split the constructor.
- New findings added as tasks:
  - Phase 1b: reachability rounds are fire-and-forget; above 40 timing-out
    targets per 20 s cycle (8 permits × 20 s / 4 s) checks accumulate without
    bound. One round in flight via `JoinSet`, `Update` aborts and restarts,
    generation filter in `poll`.
  - Phase 1b: `interval` is not reset by `Update`, so `Update` + tick can run
    two rounds back to back (the race behind Remmona's `check_now=False`).
  - Phase 1a: `ip` through `run_command_with_timeout` (2 s).
  - Phase 3: batch reachability events per poll (badges/repaint/filter once)
    on top of the unchanged-status guard; skip empty polls.
  - Phase 4 (conditional): dashboard dots updated in place instead of a full
    card rebuild per changed poll.
  - Phase 6 (conditional): global stylesheet before `setupUi()`; lazy
    registration of the 2.4 MB Nerd Font.
- Confirmed from the first review: startup reachability is queued once (the
  constructor's `refreshNetwork` → `refreshReachability` sends an empty target
  list before the snapshot loads); `applyPalette` does not rebuild the
  sidebar; prefetch and the QtQuick/WebEngine pre-warm do not apply.
- Status: plan only. No code changed.

## Baseline (Phase 0)

Connection count: 5 (`scampi-cli list`), no repeated `(host, port, type)`;
synthetic DB: 60 connections / 15 groups. Build: `just build` (Debug, the
binary `just run` starts). Instrumentation: `startup-perf-timing.patch`
(`git apply` it to repeat the measurements; never commit it applied).

Offscreen (`--smoke-test`, agent), duration of each step in ms, median of 7
(cold: 3; cold = `POSIX_FADV_DONTNEED` on the binary, its `ldd` libraries and
the Qt platform plugins):

| step | empty warm | 60 warm | 60 cold |
|---|---|---|---|
| `QApplication` + fonts + crash reporter | 17.7 | 18.0 | 44.7 |
| `loadSettings` | 0.8 | 0.7 | 44.6 |
| `setupUi` | 48.8 | 48.1 | 56.7 |
| `setupMenus` + `setupStatusBar` | 1.9 | 1.9 | 3.9 |
| `applyTheme` | 44.4 | 44.1 | 46.4 |
| timers + `ip monitor` start | 1.0 | 0.6 | 12.9 |
| `refreshNetwork` | 6.4 | 7.3 | 26.3 |
| `loadSnapshot` (sidebar 8.4, dashboard 0.3, rest) | 0.3 | 15.4 * | 28.4 * |
| **`MainWindow` constructed (from `main()`)** | **121.2** | **120.9** | **235.6** |
| one `DashboardWidget` rebuild (`syncDashboardReachability`) | — | 4.7 | 4.0 |
| one changed `setReachability()` | — | 0.06 | 0.07 |
| 60 unchanged `setReachability()` | — | 0.59 | 0.64 |

\* includes ~5.3 ms of the measurement spans themselves.

Offscreen show + first paint (60 warm, median of 7): `show()` returns at
149.7 ms, first `QEvent::Paint` at 152.4 ms.

Font registration split (60 warm, median of 9): Inter 11.7 ms (first font
registration initializes the font database), JetBrains Mono 0.4 ms, Nerd Font
2.6 ms.

Gates decided from these numbers:

- Phase 4 (dashboard in place): **skipped**. One rebuild is 4.0–4.7 ms with 60
  connections, under the ~8 ms gate.
- Phase 5 (endpoint dedupe): **skipped**. The real DB has no repeated
  `(host, port, type)`.
- Phase 6 (constructor CPU): `setupUi` and `applyTheme` exceed 10 ms, so the
  global stylesheet before `setupUi()` was tried (A/B, 60 warm, median of 11,
  offscreen first paint): 149.4 → 145.2 ms. The 40 ms saved in `applyTheme`
  moves to `setupUi` (+17 ms) and to the first per-widget stylesheet
  (`updateTailscaleButton`, 1 → 18 ms): lazy first use of the style/font
  machinery is paid either way. **Not adopted**: ~3 % for a styling-order
  change that only offscreen tests can check. Nerd Font lazy registration:
  **skipped**, 2.6 ms.

Real Wayland session (developer: `git apply plans/features/startup-perf-timing.patch`,
`SCAMPI_STARTUP_TIMING=1 just run`, revert with `git apply -R`), ms from
`main()`:

| scenario | to `show()` | to first paint | notes |
|---|---|---|---|
| warm cache | — | — | pending |
| cold cache | — | — | pending |

## After Phases 1–3 (2026-11-19)

Same harness, offscreen, 60-connection DB, median of 7 (cold and stub: 3):

| scenario | `MainWindow` constructed | to `show()` | to first paint | notes |
|---|---|---|---|---|
| warm, before | 120.9 | 149.7 | 152.4 | `refreshNetwork` 7.3 ms on the UI thread |
| warm, after | 111.9 | 124.3 | 127.5 | `refreshNetwork` 0.1 ms; the worker's result is applied at 125.6 ms |
| cold, after | 408.9 | 437.6 | 441.6 | not comparable, see below |
| `ip` stub sleeping 5 s, after | 113.0 | 126.2 | 127.9 | before: 2 × 5 s on the UI thread (≥ 10 s) |

Cold numbers are noise on this machine: `setupUi`, untouched by this work,
took 57 ms in the baseline cold runs and 206 ms now. The desktop session maps
the same Qt libraries, so `POSIX_FADV_DONTNEED` evicts a varying share of
them. Only warm and stub runs are used for comparisons.

## Implementation log (2026-11-19)

- Phase 1a: `collect_netinfo()` runs both `ip` calls through
  `run_command_with_timeout` (`IP_COMMAND_TIMEOUT` = 2 s). Tests: a hung
  `sh -c 'exec sleep 5'` returns `None` within 2 s at a 200 ms timeout; a fast
  command keeps its output.
- Phase 1b: `scampi-reachability` keeps one round in a `JoinSet`; ticks while
  it runs are skipped; `Update` drops the set (aborting its tasks and freeing
  their permits), starts the new round and calls `interval.reset()`. Events
  carry the generation of their `update`; `poll` keeps only the current one.
  The checker is injected (`Reachability::with_checker`), production uses
  `check_target`. Tests (paused tokio clock / real thread with a fake
  checker): no new checks while a round hangs; one round per `Update` and the
  schedule restarts from it; an `Update` while 8 hung checks hold every
  permit still completes, and a queued event from an older generation is
  dropped. Mutation-checked: removing `reset()` or the `JoinSet` swap, or
  the "skip while running" check, fails a test. The planned extra first
  `tick().await` turned out redundant (`reset()` already discards the
  immediate tick) and was not kept.
- Phase 2: `MainWindow::refreshNetwork()` starts `QtConcurrent::run(networkInfo)`
  through `m_networkWatcher`; a request while one runs sets
  `m_networkRefreshQueued` (one more fetch after it). `applyNetworkInfo()`
  holds the old body; the first result does not restart reachability. UI test
  `mainWindowNetworkRefreshDoesNotBlock` (1.5 s `ip` stub): constructor
  < 1000 ms, dashboard refresh click < 500 ms.
- Phase 3: `ConnectionListWidget::setReachability(QVector<ReachabilityEvent>)`
  replaces the per-item method: unchanged statuses are skipped, badges,
  repaint and the online filter run once per poll and only on a change.
  `pollReachability` still syncs the dashboard on empty polls (session paths
  depend on it). `sideBarGroupsAndFilters` covers a mixed batch.
- Phases 4 and 5 skipped by their gates; Phase 6 measured and not adopted (see
  Baseline).
- Docs: «Network status» extended and «Startup and the UI thread» added in
  `docs/en/architecture.md` / `docs/it/architettura.md`.
- Still open: the developer's real-session row.
