# Startup — window before blocking bridge work

Source: Remmona commit `72792bd` (`perf(startup): finestra prima del lavoro
pesante, prefetch dei file, sidebar senza query inutili`). Only part of that
commit transfers: the interpreter import graph, the 200 MB WebEngine load and
the GIL contention do not exist here. See "Out of scope" for what is
deliberately not ported.

## Phase 0 — baseline (measure first)

- [ ] Add throwaway `SCAMPI_STARTUP_TIMING` instrumentation: `QElapsedTimer`
      started at the top of `main.cpp`, logged at `window.show()` and at the
      first `MainWindow::paintEvent`. `qWarning` is the existing C++ precedent
      (`apps/desktop/terminal_schemes.cpp:24`).
- [ ] Record warm and cold (page cache evicted from the binary and its Qt
      libraries) numbers plus the connection count (`scampi-cli list`) in
      `startup-perf-progress.md`.
- [ ] Remove the instrumentation once the table is recorded; it must not ship.

Acceptance: baseline table exists and the numbers decide whether Phase 3 and
Phase 4 are worth executing (they are conditional).

## Phase 1 — no subprocess or IPC before `show()`

Files: `apps/desktop/main_window.cpp`, `apps/desktop/main_window.h`,
`apps/desktop/tests/ui_tests.cpp`.

Today `refreshNetwork()` runs in the `MainWindow` constructor
(`main_window.cpp:265`), i.e. before `window.show()` (`main.cpp:206-217`). It
calls `networkInfo()` synchronously (`rust_bridge.cpp:772-800`), which spawns
`ip -j addr` and `ip -j route` (`scampi-network/lib.rs:680-683`, no timeout) and
then `tailscale` (`scampi-network/lib.rs:339,416`, two sequential 5 s
timeouts). Worst case the window stays invisible for ~10 s.

- [ ] Replace `refreshNetwork();` in the constructor with
      `QTimer::singleShot(0, this, &MainWindow::refreshNetwork);`.
- [ ] Add `bool m_networkInitialized = false;` to `main_window.h`. In
      `refreshNetwork()` capture `wasInitialized = m_networkInitialized` before
      assigning `m_network`, set it to `true`, and call
      `refreshReachability()` only when `changed && wasInitialized`. The
      deferred first call now lands after `loadSnapshot()` already queued a
      round; without the guard every connection is checked twice.
- [ ] Confirm the Tailscale pill is hidden for at most one event-loop turn and
      the dashboard network strip fills on that turn (no toast on first load,
      same as today).
- [ ] Add UI test `mainWindowConstructorDoesNotRunNetworkCommands`: prepend a
      temp dir containing an executable `ip` stub (`sleep 5`) to `PATH`,
      construct `MainWindow` with a temp DB, assert construction < 1000 ms,
      restore `PATH` with an RAII guard, and do **not** spin the event loop.
      This fails before the fix because `collect_netinfo()` spawns `ip`
      synchronously.
- [ ] `just build`, `just test`.

Acceptance: nothing synchronous in the constructor path reaches
`networkInfo()`; the new test passes; `just everything` is green.

## Phase 2 — sidebar unchanged-status guard

Files: `apps/desktop/connection_list.cpp`.

`scampi-reachability` re-emits an event for every target every 20 s even when
the status is unchanged, and `ConnectionListWidget::setReachability`
(`connection_list.cpp:726-736`) recomputes group badges, tooltips and repaints
each time. Unlike Remmona this costs no database queries, so the gain is small;
the guard is cheap.

- [ ] Early-return at the top of `setReachability`:
      `if (m_reachability.value(id) == status) return;`.
- [ ] No new test: the guard has no observable contract beyond skipping
      redundant work, and `rebuild()` already seeds items from `m_reachability`.
      Verify with the existing UI tests.

Acceptance: repeated identical statuses produce no repaint work; statuses still
update on change.

## Phase 3 — conditional: take `networkInfo()` off the UI thread

Execute only if Phase 0 or a manual hang (stop `tailscaled`, keep the CLI on
`PATH`) shows that the periodic refresh blocks the UI. Note this is not only a
startup problem: `m_networkTimer` (10 s) and the `ip monitor` debounce both call
`refreshNetwork()` on the UI thread.

- [ ] Move `networkInfo()` to a worker with the existing `QtConcurrent` +
      `QFutureWatcher` shape used by `toggleTailscale` (`main_window.cpp:1541`)
      or a Rust worker + C++ poll matching `scampi-reachability`.
- [ ] Add a generation counter and ignore results from an older generation
      (three callers can overlap: timer, `ip monitor`, post-toggle refresh).
- [ ] Keep `refreshReachability()` triggered only by a *changed, completed*
      result, and only after the first result.

Acceptance: no bridge call on the UI thread can block longer than the poll
interval; the dashboard strip still reflects the latest network state.

## Phase 4 — conditional: reachability dedupe and generation

Execute only if `scampi-cli list` shows repeated `(host, port)` pairs, or if a
network change during a check cycle produces a visible stale status.

Files: `crates/scampi-reachability/lib.rs`, `crates/scampi-bridge/lib.rs`.

- [ ] Group targets by `(host, port, type)`: one handshake per group, then
      classify every target in the group with the existing
      `classify_fingerprint` against its own stored fingerprint. This requires
      splitting `check_ssh` into "probe → actual fingerprint" and "classify".
- [ ] Replace fire-and-forget `tokio::spawn` with a `JoinSet`; on `Update`,
      `abort_all()` the previous round so stale probes neither consume permits
      nor deliver events.
- [ ] Add a generation to `Command::Update`/`Event` as a second line of defence
      and drop stale events before they cross the ABI.
- [ ] Tests: pure `group_targets` unit test (duplicates collapse), existing
      fingerprint classification tests still pass, stale-generation event is
      dropped.

Acceptance: one probe per `(host, port, type)` per cycle; a status update can
never be overwritten by a result from an older target set.

## Phase 5 — documentation

- [ ] Add a startup section to `docs/it/architettura.md`: pre-show invariant (no
      subprocess or IPC), what still runs before `show()` (settings, snapshot,
      theme; reachability starts its own thread), and the deferred netinfo
      refresh.
- [ ] Fill the before/after numbers in `startup-perf-progress.md`.
- [ ] `just everything`.

## Out of scope

- `core/prefetch.py`: it hides Python import cost (0.56 s warm / 1.3 s cold in
  Remmona) and the 200 MB `libQt6WebEngineCore` read. A Rust binary has no
  import graph and no WebEngine; expected gain here is tens of ms against real
  complexity. Do not port.
- `QQuickWidget` 1×1 RHI pre-warm: `apps/desktop` has no `QWebEngine*`,
  `QQuick*` or `QOpenGL*` widget, so the native-window-recreation gotcha does
  not exist. The terminal is a plain `QWidget`.
- Remmona's `paintEvent` + 1.5 s fallback machinery: only needed to order
  Chromium init after the first frame. `QTimer::singleShot(0)` after `show()` is
  enough here; no `paintEvent` override should be added for this.
