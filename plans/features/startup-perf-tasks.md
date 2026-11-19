# Startup and periodic work — no blocking on the UI thread

Source: Remmona commit `72792bd` (`perf(startup): finestra prima del lavoro
pesante, prefetch dei file, sidebar senza query inutili`), reviewed twice
(the second time against measurements). Only part of that
commit transfers: the Python import graph, the 200 MB WebEngine load and GIL
contention do not exist here. See "Out of scope".

Measured on 2026-11-19 (`scampi --smoke-test`, offscreen, empty DB, temp XDG
dirs, warm cache): the whole constructor path to exit is ~150 ms, of which
~40 ms is process + Qt startup before `MainWindow` and ~10 ms is
`networkInfo()` (strace 190.5 → 200.9 ms). With an `ip` stub that sleeps 2 s
the same run takes 4.2 s: both `ip` calls are sequential and unbounded. The
problem worth fixing is therefore unbounded blocking on the UI thread — at
startup *and* every 10 s — not the warm-path milliseconds.

Phases 1–3 are unconditional and ordered by risk/independence. Phases 4–6 are
gated on Phase 0 numbers.

## Phase 0 — baseline (measure first)

- [x] Throwaway `SCAMPI_STARTUP_TIMING` instrumentation, one `QElapsedTimer`
      started at the top of `main()`, `qWarning` (precedent:
      `apps/desktop/terminal_schemes.cpp:24`) at these checkpoints:
      `QApplication` constructed, fonts registered, `installCrashReporter`
      done, and inside `MainWindow::MainWindow` after `loadSettings`,
      `setupUi`, `setupMenus`, `setupStatusBar`, `applyTheme`,
      `refreshNetwork`; then after `loadSnapshot()`, after `show()`, and at
      the first `QEvent::Paint` seen by an event filter installed on the
      window from `main.cpp` (no `paintEvent` override).
- [x] Also time one `DashboardWidget::rebuild()` and one
      `ConnectionListWidget::setReachability()` (gates Phase 4 and Phase 3's
      batching value).
- [x] Agent: offscreen numbers via `--smoke-test` with an empty DB and with a
      synthetic DB of ~60 connections in ~15 groups (Remmona's size), warm
      and cold. Cold = `os.posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED)` on
      the binary and every library from `ldd build/apps/desktop/scampi` plus
      `plugins/platforms`, as Remmona did.
- [ ] Developer: the same checkpoints on the real Wayland session (agents must
      not start the app on a display; see AGENTS.md), with the real DB
      (`scampi-cli list` for the count).
- [x] Record everything in `startup-perf-progress.md`, then remove the
      instrumentation; it must not ship. Kept as
      `startup-perf-timing.patch` (applies to the final code) for the
      developer step above.

Acceptance: the table shows the per-step split of the constructor, the
`rebuild()`/`setReachability()` costs, and the real-display show → first-paint
delay. Phases 4–6 are decided from it.

## Phase 1 — Rust: bounded subprocesses, bounded reachability rounds

Files: `crates/scampi-network/lib.rs`, `crates/scampi-reachability/lib.rs`.
Independent of the UI; can land first.

### 1a — `ip` with a timeout

`collect_netinfo()` (`scampi-network/lib.rs:677-683`) runs `ip -j addr` and
`ip -j route show default` with `Command::output()`: no timeout, so a hung
`ip` blocks forever (not "~10 s" — only the Tailscale steps are bounded).

- [x] Run both through the existing `run_command_with_timeout` with a 2 s
      timeout each. Keep the current semantics: `addr` requires a successful
      exit, `route` does not.
- [x] Test: `run_command_with_timeout` on `sh -c 'sleep 5'` with 200 ms returns
      `None` in well under 1 s and leaves no child (the function already
      kills and reaps; this pins it). No `PATH` mutation in Rust tests
      (edition 2024 `set_var` is `unsafe` and races parallel tests).

### 1b — one round at a time, `Update` restarts the schedule

`run()`/`spawn_checks()` (`scampi-reachability/lib.rs:104-153`) fire-and-forget
one `tokio::spawn` per target on every 20 s tick. Throughput is bounded by
`MAX_CONCURRENT = 8` and `CHECK_TIMEOUT = 4 s`: at most 8 × 20 / 4 = 40
timing-out targets per cycle. Above that (e.g. 62 connections with the VPN
down) ~22 tasks per cycle accumulate without bound, statuses get
progressively staler and memory grows. Separately, `tokio::time::interval`
ticks immediately and is not reset by `Update`, so an `Update` followed by a
tick in the same or next `select!` turn runs two full rounds back to back —
the same "every host checked twice" bug Remmona fixed with `check_now=False`,
here as a race (startup if the first `Update` is already queued when the
worker starts; any network change shortly before a tick).

- [x] Keep the in-flight round in a `JoinSet`. On tick: reap finished tasks
      (`try_join_next`); if the round is still running, skip the tick.
- [x] On `Update`: `abort_all()` the current round (aborted tasks drop their
      semaphore permits), start the new round immediately, then
      `interval.reset()` so the next periodic round is a full
      `POLL_INTERVAL` later. ~~Consume the interval's immediate first tick at
      startup~~: not needed, `reset()` also discards the pending immediate
      tick (verified: removing the extra `tick().await` keeps the test green,
      removing `reset()` fails it).
- [x] Generation: `Reachability::update` bumps an `AtomicU64`; tasks send
      `(generation, Event)`; `Reachability::poll` drops events older than the
      current generation. Events that were already in the channel when the
      target set changed can then never overwrite fresh statuses. The public
      `Event`/FFI JSON shape does not change.
- [x] Make the scheduler testable: parametrize the round runner over a checker
      (`Fn(Target) -> impl Future<Output = String>`), production passes the
      existing `check_tcp`/`check_ssh` dispatch.
- [x] Tests with `tokio::time::pause()` and a fake checker:
      - a checker that never completes: ticks during the round spawn no new
        checks (call count stays at `targets.len()`);
      - `Update` while 8 hung checks hold every permit: the new round still
        completes (permits released by abort) and only new-generation events
        come out of `poll`;
      - after `Update`, exactly one round runs in the first
        `POLL_INTERVAL - 1 s`;
      - existing `fingerprint_classification` /
        `refused_tcp_target_is_unreachable` keep passing.

Acceptance: never more than one round in flight; a round can never be
overwritten by an older one; `just test`, `just lint`.

## Phase 2 — `networkInfo()` off the UI thread (startup and periodic)

Files: `apps/desktop/main_window.cpp`, `apps/desktop/main_window.h`,
`apps/desktop/tests/ui_tests.cpp`.

Replaces the earlier "Phase 1: `QTimer::singleShot(0)`" and the conditional
"Phase 3". `singleShot(0)` alone is not enough: it fires on the first
event-loop turn, which on Wayland usually precedes the compositor's first
frame callback, so the blocking call can still land before anything is drawn;
and `refreshNetwork()` also runs from `m_networkTimer` (10 s), the `ip monitor`
debounce, the dashboard refresh button and after Tailscale toggles — each one
a UI freeze for as long as `ip`/`tailscale` take. Moving the work to a worker
fixes startup ordering and the periodic freezes with one change, so no
`paintEvent` machinery is needed.

- [x] `refreshNetwork()` becomes a request: if no fetch is in flight, start
      `QtConcurrent::run(networkInfo)` with a `QFutureWatcher` (same shape as
      `toggleTailscale`, `main_window.cpp:1540`); if one is in flight, set
      `m_networkRefreshQueued = true`. On completion apply the result (today's
      body: dashboard strip, toast, Tailscale pill, reachability) and, if
      queued, start exactly one more fetch. At most one worker ever runs, so
      a hung `ip` cannot pile up pool threads.
- [x] `bool m_networkInitialized`: the first completed result never toasts
      (already true: `previous` is empty) and does not call
      `refreshReachability()` — `loadSnapshot()` already queued that round;
      later results call it only when `changed`.
- [x] The constructor keeps calling `refreshNetwork()` (now non-blocking).
      The Tailscale pill stays hidden until the first result, as today.
- [x] Shutdown: the watcher is parented to `MainWindow`, so a result arriving
      after destruction is never delivered. [INFERENCE: Qt's global pool waits
      for running tasks at exit; with 1a the worst case is bounded by 2 × 2 s
      `ip` + 2 × 5 s Tailscale.] Verify the exit path does not touch freed
      state.
- [x] UI test `mainWindowNetworkRefreshDoesNotBlock`: prepend a temp dir with
      an executable `ip` stub to `PATH` via an RAII guard (existing
      `ScopedEnv`), construct `MainWindow` with a temp DB, assert construction
      < 1000 ms, then click the dashboard refresh button (`refreshNetwork()`
      is private) and assert it returns < 500 ms. The stub sleeps 1.5 s, under
      the 2 s timeout from 1a, so the old code would take ≥ 3 s.

Acceptance: no bridge call that spawns a process or touches a socket runs on
the UI thread; the dashboard strip and Tailscale pill still update; the new
test passes; `just test`, `just lint`.

## Phase 3 — sidebar: skip no-ops, batch per poll

Files: `apps/desktop/connection_list.cpp`, `apps/desktop/connection_list.h`,
`apps/desktop/main_window.cpp`.

`scampi-reachability` re-emits every target every 20 s even when unchanged,
and `ConnectionListWidget::setReachability` (`connection_list.cpp:726-737`)
recomputes every group badge, repaints, and re-runs `applyFilters()` (online
filter on) *per event*. `MainWindow::pollReachability`
(`main_window.cpp:1810-1820`) also recomputes the dashboard sets every second
even with no events.

- [x] `setReachability`: early-return when `m_reachability.value(id) ==
      status` (`value()` defaults to `Unknown`, matching `rebuild()`'s
      seeding).
- [x] Batch API: `setReachability(const QVector<ReachabilityEvent> &)`
      replaces the per-item method (no other caller): apply the changed
      entries, then badges/repaint/filter once. ~~`pollReachability` returns
      early when `events` is empty~~: dropped, several session paths
      (`setConnectionStatus` without `syncDashboardReachability`) rely on the
      poll's dashboard sync, which costs three small set builds.
- [x] UI test (`sideBarGroupsAndFilters`): a batch with one changed and two
      unchanged statuses updates the changed item's role, the group's online
      badge and the online filter. An unchanged-only batch has no observable
      result beyond the skipped work, so it has no assertion of its own.

Acceptance: identical statuses cause no work; a poll causes at most one
badge/filter pass.

## Phase 4 — conditional: dashboard updates in place (skipped: 4.0–4.7 ms)

Execute only if Phase 0 shows `DashboardWidget::rebuild()` above ~8 ms with
~60 connections.

`DashboardWidget::setReachability` (`dashboard.cpp:521-532`) already skips
identical sets, but any change rebuilds every card (widget re-creation +
per-widget stylesheets). During the first round results arrive across several
1 s polls, so the dashboard is torn down and rebuilt about once per second.

- [ ] Keep card widgets keyed by connection id and update only the
      reachability dot/label when the online/unverified/mismatch sets change;
      full `rebuild()` only on snapshot or layout changes.
- [ ] Preserve the existing guard's reason (no rebuild while a nested modal
      loop holds card widgets).

## Phase 5 — conditional: reachability dedupe by endpoint (skipped: no duplicates)

Execute only if `scampi-cli list` shows repeated `(host, port, type)` pairs.

- [ ] Group targets by `(host, port, type)` inside a round: one probe per
      group, then classify each target with `classify_fingerprint` against its
      own stored fingerprint (split `check_ssh` into "probe → actual
      fingerprint" and "classify").
- [ ] Pure `group_targets` unit test (duplicates collapse, distinct
      fingerprints still classified separately).

## Phase 6 — conditional: constructor CPU (tried, not adopted; see progress)

Execute only for steps Phase 0 shows above ~10 ms.

- [ ] `qApp->setStyleSheet(themeStylesheet(...))` runs in `applyTheme()` after
      `setupUi()` (`main_window.cpp:237-240`), forcing a full re-polish of
      every widget already built. Apply the global stylesheet before
      `setupUi()` and keep per-widget palette application after it.
- [ ] `main.cpp:31-33` registers 3.6 MB of fonts before the window. The
      2.4 MB `JetBrainsMonoNerdFontMono-Regular.ttf` is only a glyph fallback
      in `terminal_widget.cpp:64-80`; register it on first terminal creation
      instead (keep Inter and JetBrains Mono eager: the UI uses them on first
      paint).

## Phase 7 — documentation

- [x] Add a section to `docs/en/architecture.md` and `docs/it/architettura.md`:
      UI-thread invariant (no subprocess or socket
      work on the UI thread; network info via a single coalesced worker),
      reachability round semantics (one round in flight, `Update` aborts and
      restarts, generation filter), and what still runs before `show()`.
- [x] Fill the before/after tables in `startup-perf-progress.md`.
- [x] `just test`, `just lint`.

## Out of scope

- `core/prefetch.py`: hides Python import cost and the 200 MB
  `libQt6WebEngineCore` read. No import graph or WebEngine here; the whole
  pre-`MainWindow` phase is ~40 ms warm. Do not port.
- `QQuickWidget` 1×1 RHI pre-warm: `apps/desktop` has no `QWebEngine*`,
  `QQuick*` or `QOpenGL*` widget; the terminal is a plain `QWidget`.
- Remmona's `paintEvent` + 1.5 s fallback: only needed to order Chromium init
  after the first frame. With Phase 2 nothing blocking remains to order.
- Remmona's `apply_theme` "refresh only if the palette changed": not needed.
  `ConnectionListWidget::applyPalette` does not rebuild the list, and
  `MainWindow::setThemeId` already returns early on the same theme.
- Remmona's debounced dashboard refresh timer: our 1 s reachability poll
  already batches; Phase 3/4 cover the remaining cost.
