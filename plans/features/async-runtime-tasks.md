# Async runtime — deadpool-sqlite, async Rust, QCoro on the Qt side

Goal: no I/O on the GUI thread and no thread parked on blocking calls. Rust
becomes async end to end on one shared tokio runtime; the DB moves to
`deadpool-sqlite`; the Qt side awaits Rust results through `QFuture` +
QCoro coroutines and receives streams as signals. QtConcurrent is removed.

Analysis done 2026-11-20 (see `async-runtime-progress.md`). Nothing compiled
or benchmarked yet; items marked **[verify]** are inferences a build must
confirm.

## Decisions

| Layer | Choice |
|---|---|
| DB | `deadpool-sqlite 0.14` + `rusqlite 0.40` (bump from 0.32), one pool owned by the bridge |
| Rust | Fully async: one multi-thread tokio runtime in `scampi-bridge`, `async fn` APIs in every I/O crate |
| Rust → Qt | Callback FFI; the C++ adapter completes a `QPromise`, callers get a `QFuture` |
| Qt one-shot | QCoro 0.13: `co_await` futures inside `QCoro::Task` coroutines (single convention; no `QFuture::then` chains) |
| Qt streams | Signals on one QObject per handle (terminal output, session status, reachability, transfer progress); Rust posts coalesced wake-ups |
| QtConcurrent | Removed with the `Qt6::Concurrent` link once nothing uses it |
| Error model | Value results (`ok` / `value` / `error`), like today's `QString *error` out-params; no exceptions across `QFuture` |

### Stays synchronous (with reason)

- `scampi-terminal` and pure FFI helpers (`scampi_bridge_version`,
  `scampi_paths`, review labels): no I/O; async only adds overhead.
- Settings load at startup: window size/theme are needed before the first
  paint; async would show a default window that then jumps. One small TOML
  read.
- `tailscaleDownSync` at exit (`main_window.cpp:2017`): must finish before
  the process quits; `block_on` on the still-alive runtime.
- `scampi-rdp` process supervision: external process; only start/stop go
  through the async path.

## Current state (2026-11-20)

- `open_default_storage()` (`crates/scampi-bridge/lib.rs:217`) opens a new
  SQLite connection per FFI call: `create_dir_all`, `SCHEMA` batch,
  `PRAGMA table_info` + column checks, `chmod`. ~18 callers.
- No WAL, no `busy_timeout`, default `synchronous` (FULL in rollback mode).
  Bitwarden sync already writes from a `QtConcurrent` thread while the UI
  writes.
- `list_connections` is N+1 (`tag_names_for_connection` per row).
- `--db` (`main.cpp:53`) only reaches `scampi_snapshot`; every mutation goes
  to the default DB through `open_default_storage()`. Bug.
- `scampi-ssh`: one OS thread + current-thread runtime per session
  (`lib.rs:604,1045`); `exec`/SFTP use std `mpsc` + `recv_timeout` 5–30 s
  (`lib.rs:351-378,860-883`); `drain_pump` spawns a thread (`lib.rs:1907`).
- `scampi-reachability`: own thread + runtime (`lib.rs:80,134`), polled every
  1 s from `MainWindow::pollReachability`.
- `scampi-network`: builds a runtime per call (`lib.rs:335`).
- `scampi-credentials`: `keyring` 3.6 `sync-secret-service` (blocking D-Bus).
- `scampi-bitwarden`: `bw` via `std::process::Command` (`lib.rs:636`) while
  holding `&Storage`.
- Terminal output polled every 16 ms (`terminal_widget.cpp:342,501`); SFTP
  transfer status every 100 ms (`sftp_browser.cpp:736`); RDP every 2 s
  (`rdp_widget.cpp:59`).
- QtConcurrent users: `bitwarden_dialog.cpp:154`, `main_window.cpp:1483`
  (auto sync), `:1569` (tailscale), `:1852` (network), `sftp_browser.cpp:959`
  (list), `:1567` (transfer), `terminal_tab.cpp:661` (exec),
  `terminal_widget.cpp:1422` (paste).

### GUI-thread blocking calls to remove

| Call site | Blocks on |
|---|---|
| `sftp_browser.cpp:1190,1229,1273,1317-1323,1488` | SFTP rename/delete/chmod/mkdir/create/symlink round trips (timeouts up to 15–30 s) |
| `tunnel_dialog.cpp:143,178,205` | `createTunnel` / `stopTunnel` through the SSH worker |
| `main_window.cpp:1095` | `bitwardenDeleteConnection` (`bw` subprocess + network) |
| `main_window.cpp:692-735,965,976,1027,1050-1062,1103` | keyring get/set (D-Bus; can hang on a locked keyring) |
| `key_manager_dialog.cpp:91,150` | key listing; RSA generation (CPU) |
| `main_window.cpp:410`, `xpipe_import_dialog.cpp:107` | XPipe import/inspect (Argon2id 12 MiB, t=3) |
| `main_window.cpp:389,446` | JSON import/export |
| `main_window.cpp:648` + every `loadSnapshot()` after a mutation (`:745,764,1002,1039,1074,1104-1193,1372`) | DB open + DDL + fsync per write, N+1 snapshot |
| `main_window.cpp:744,762-763,1001,1358-1369` | `setConnectionLastError`, `recordHostFingerprint` |
| `main_window.cpp:1820,1843` | reachability poll/update (cheap today, replaced by signals) |
| `main_window.cpp:337,531,560-574,1211` | `saveSettings` on toggles |

## Boundary contract (FFI ↔ C++)

Every phase from 2 on depends on these invariants; tests must pin them.

1. **Exactly one callback per request**: success, error, cancel, and panic
   (`catch_unwind` inside the task). C++ frees the `QPromise` in one place.
2. **Never inline**: the callback never runs inside the FFI call that started
   the request; it always comes from a runtime thread.
3. **No widget access from the callback**: it completes the promise or posts a
   queued event only. JSON parsing may happen on the worker thread.
4. **Cancel is best-effort**: `scampi_request_cancel(handle)` aborts the task;
   the callback still fires once, with a `Cancelled` status.
5. **Coalesced streams**: Rust sets an atomic "pending" flag and posts at most
   one wake-up; the GUI drains (e.g. `scampi_ssh_read`) and keeps its frame
   cap.
6. **Value errors**: results carry `{ok, value, error}`; no exceptions across
   `QFuture`.
7. **No `block_on` on runtime threads**: sync FFI entry points (startup
   settings, shutdown tailscale) are only called from Qt threads.

## QCoro rules

- Fire-and-forget from slots goes through `QCoro::connect(task, this, …)`;
  long member coroutines hold a `QPointer` guard and check it after every
  `co_await` (the object can be destroyed while suspended).
- Coroutine parameters by value; no capturing lambda coroutines. Enforced by
  `cppcoreguidelines-avoid-reference-coroutine-parameters` and
  `cppcoreguidelines-avoid-capturing-lambda-coroutines` in `.clang-tidy`.
- Every user-triggered async action has a busy state (disabled action/button
  or spinner) so a double click cannot start two coroutines.
- Mutations return the new snapshot from the same Rust task with a monotonic
  generation number; `MainWindow` drops snapshots older than the one shown.
- Modal `exec()` inside a coroutine runs a nested event loop: do not hold
  borrowed state across a dialog.

## Phase 1 — rusqlite 0.40 + deadpool-sqlite async `Storage`

Files: workspace `Cargo.toml`, `crates/scampi-storage/{db.rs,model.rs,lib.rs}`,
`crates/scampi-storage/tests/*`, `crates/scampi-cli/main.rs`,
`crates/scampi-bitwarden/lib.rs` (signatures only; behaviour in Phase 3).

- [x] Bump `rusqlite` to `0.40` (keep `bundled`); add
      `deadpool-sqlite = "0.14"` (default `rt_tokio_1`) and `tokio` to the
      workspace dependencies. The bump compiled with no source changes.
- [x] Move every `Storage` method body into a free function over
      `&Connection` / `&mut Connection` (`crates/scampi-storage/ops.rs`).
      Transactions stay inside one function; `delete_connection` is now one
      transaction; multi-statement writers use `IMMEDIATE` transactions.
- [x] Async `Storage { pool, path }`: `Storage::open(path).await` creates the
      pool, then runs `SCHEMA`, `ensure_connection_columns` and
      `set_file_permissions` once. Methods are `async fn` wrappers over
      `interact`. Public `Storage::interact` + `scampi_storage::ops` let the
      bridge run multi-step flows on one connection.
- [x] `post_create` hook per connection: `journal_mode=WAL`,
      `synchronous=NORMAL`, `busy_timeout` 5 s. Pool `max_size` 4.
- [x] `prepare_cached` for the hot statements.
- [x] Snapshot N+1 removed (one tags join, grouped in Rust).
- [x] `StorageError`: `Pool`, `Build`, `Interact(String)` (the deadpool
      error carries a non-`Sync` panic payload; only "panicked"/"aborted" is
      kept).
- [x] `peek_connections` and `import_legacy` async.
- [x] `scampi-cli`: `#[tokio::main]`.
- [x] Tests to `#[tokio::test]`; new `tests/pool.rs`: pragmas active after
      open, concurrent writers + readers on one file without
      `SQLITE_BUSY`, snapshot tags equal the old per-row query, dropping
      `Storage` outside the runtime does not panic (deadpool closes idle
      connections on the runtime: `Storage` keeps the runtime handle and
      enters it on drop).

Acceptance: `just test` and `just lint` pass; `scampi-cli migrate`/`list`
run; no per-call open remains. **Done 2026-11-20.**

## Phase 2 — shared runtime, app state, callback FFI, QCoro wiring

Files: `crates/scampi-bridge/{lib.rs,request.rs,bridge_tests.rs}`,
`apps/desktop/{rust_api.h,rust_bridge.h,rust_bridge.cpp,main.cpp,
main_window.cpp,main_window.h,tests/ui_tests.cpp}`, `CMakeLists.txt`,
`apps/desktop/CMakeLists.txt`, `.clang-tidy`.

### 2a — Rust bridge core

- [x] `LazyLock<Runtime>` (`request.rs`): multi-thread, 2–4 workers,
      `scampi-rt` threads, `enable_all`, never dropped.
- [x] `scampi_init(database_path)` (NULL/empty = default path, relative
      paths made absolute). App state is replaceable (UI tests re-init per
      XDG dir); in-flight requests keep their old state. `--db` now governs
      every DB write (smoke-checked: no default `scampi.db` is created).
- [x] Request machinery per the contract (`spawn_request`,
      `scampi_request_cancel`/`_free`). Cancel is a `Notify` the task selects
      on first, so the callback always fires from the task; NULL callback
      accepted (response freed internally). Transitional `block_on` refuses
      to run on a runtime thread.
- [x] `open_default_storage()` removed; DB FFI in callback form. Mutations
      return `{result, snapshot}`; snapshots carry `generation` (taken under
      a process-wide lock when the read transaction starts). Last-session
      calls do not need init (file path from `AppPaths` at call time).
- [x] Contract tests (`bridge_tests.rs`): exactly-once on success, error,
      panic, cancel; never inline; async argument errors; free does not
      cancel; `block_on` refuses runtime threads; not-initialised error;
      mutation returns a newer snapshot; re-init keeps in-flight requests.

### 2b — C++ adapter and QCoro

- [x] QCoro 0.13 via `FetchContent_Declare(QCoro6 … GIT_TAG v0.13.0
      FIND_PACKAGE_ARGS 0.13 COMPONENTS Core Test)`; system package used on
      Arch, forced source build also configures (static). Targets are
      `QCoro6::Core` / `QCoro6::Test` (the versionless aliases exist only
      in the installed config). `qcoro_enable_coroutines()`.
- [x] `.clang-tidy`: the two coroutine checks enabled.
- [x] Adapter: heap `PendingRequest<T>` (`QPromise<Result<T>>` + parser) as
      `ctx`; the callback parses, frees the response, adds exactly one
      result, finishes, deletes. Wrappers return an awaitable
      `BridgeRequest<T>` (owns its `QFutureWatcher`, resumes on the GUI
      thread, works with `QCoro::waitFor`, has `waitForFinished()`), not a
      bare `QFuture`: awaiting `QFuture` through QCoro trips a
      clang-analyzer leak report inside QCoro's header that cannot be
      suppressed. `Result<T>` = `ok`/`cancelled`/`value`/`error`.
- [x] `bridge::` namespace wrappers; old sync wrappers deleted.
- [x] `MainWindow`: `loadSnapshot` + every DB slot are coroutines
      (`QPointer` guard after each `co_await`, by-value params);
      `applySnapshot` drops older generations; `BusyAction`/`BusyRow` guard
      double triggers; records copied out of `m_snapshot` before prompts
      (a snapshot can land during a nested event loop).
      `saveLastSession` at close blocks on `waitForFinished()` (like
      `tailscaleDownSync`).
- [x] `main.cpp`: `initBridge(--db)` before `MainWindow` (message box + exit 1
      on failure); smoke paths via `QCoro::waitFor`.
- [x] UI tests: init per temp DB; new `bridgeMutationsUseInitialisedDatabase`
      and `mainWindowLoadsSnapshotAsynchronously`.
- [x] Close the pool at exit: `scampi_shutdown` (Phase 3 wave) takes the
      state and awaits `Storage::close()` (idle connections closed on a
      blocking thread, then `pool.close()`); `main.cpp` calls it through an
      RAII guard after the window is destroyed. No `-wal`/`-shm` after exit
      (smoke-checked).
- [x] QCoro source fallback no longer installs QCoro's own headers/libraries:
      CMake minimum is 3.28 and `FetchContent_Declare(QCoro6 ... EXCLUDE_FROM_ALL)`
      keeps a source build out of our install tree (the static link suffices).
      The system package is used unchanged when present.

Acceptance: DB CRUD and snapshot never run on the GUI thread; `--db` writes
land in the selected file; `just test`, `just lint` pass. **Done
2026-11-20** except the QCoro install item.

## Phase 3 — keyring, Bitwarden, XPipe, keys, settings writes

Files: `crates/scampi-{credentials,bitwarden,storage,bridge}`,
`apps/desktop/{rust_api.h,rust_bridge.*,main.cpp,main_window.*,
bitwarden_dialog.*,key_manager_dialog.*,xpipe_import_dialog.*,tunnel_dialog.*,
tests/ui_tests.cpp}`.

- [x] `scampi-credentials`: stay on `keyring` 3.6. `CredentialManager` replaced
      by `Keyring<B>` (`system()` = process-wide `Keyring<SystemBackend>`):
      one `Semaphore` permit moved into the `spawn_blocking` task (a timed-out
      caller never lets the next call run beside a hung one), 60 s timeout
      covering queue wait. `CredentialError::{Timeout, Unavailable, Join}`.
      Passphrase read merged (`Some("")` = no-passphrase marker);
      `has_passphrase` removed. Tests: `tests/keyring.rs`.
- [x] `scampi-bitwarden`: `tokio::process` (`kill_on_drop`), async client;
      `BwClient::connect(Login)`; `BwCli::at(path)` for tests
      (`tests/cli.rs`: session saved, stderr last line, two-factor prefix,
      missing binary). A keyring `Timeout`/`Join` aborts the whole sync (an
      empty password must not be pushed); refused writes during pull are
      still ignored; `from_saved_session` treats keyring errors as "no
      session" (logged).
- [x] XPipe inspect/import and keys: `spawn_blocking`; XPipe keyring writes
      after the DB work (a keyring timeout counts the rest as
      `credentials_failed`).
- [x] Settings patches and managed-key manifest updates serialised through
      one async lock (reads too: `load_or_migrate` can write); concurrent
      patch test (12 patches, no lost update). Startup `scampi_settings`
      stays sync.
- [x] FFI in callback form for keyring, settings patch, XPipe, keys,
      Bitwarden sync/auto sync/delete, host fingerprint (mutation shape where
      the DB changes). `scampi_passphrase_has` removed;
      `scampi_bitwarden_available` stays sync.
- [x] Qt `MainWindow` coroutines: connect/SFTP credentials
      (`connectionCredentials`), open-all and session restore open one at a
      time, RDP start, passphrase retry (dangling dialog pointer fixed), edit
      dialog prefetch (connection + password + passphrase concurrently,
      loading status; aborted with a warning if the keyring cannot be read),
      `storeConnectionSecrets`, delete (Bitwarden → DB → sync → keyring),
      XPipe import, single-flight Bitwarden auto sync, host fingerprint,
      ordered/merged `persistSettings` (close waits for the in-flight write,
      then the final one). Snapshots from auto sync / fingerprint are applied
      only when something changed (avoids restarting reachability checks).
- [x] Dialogs: Bitwarden (`syncCompleted(const Snapshot &)` → `applySnapshot`),
      key manager (busy status, keyring failure now warns), XPipe inspection
      (loading state, stale inspections dropped), tunnel settings save.
- [x] QtConcurrent removed from `bitwarden_dialog.cpp` and the auto sync.

Acceptance: UI test `bitwardenDialogSyncDoesNotBlock` (sleeping `bw` stub on
`PATH`: click returns < 500 ms, busy state shown, error shown after the stub
exits). **Done 2026-11-20.**

Known limit: a hung keyring call holds the single permit until the D-Bus call
returns; callers get "keyring non risponde" after 60 s, and later keyring
calls time out until it clears.

## Phase 4 — `scampi-ssh` on the shared runtime

Files: `crates/scampi-ssh/lib.rs`, `crates/scampi-ssh/tests/*`,
`crates/scampi-bridge/lib.rs`, `apps/desktop/{terminal_widget,terminal_tab,
sftp_browser,tunnel_dialog,main_window}.cpp` + headers.

- [x] Spawn `run_async` on the bridge runtime instead of
      `thread::Builder` + current-thread runtime (`lib.rs:604-617,
      1036-1081`); `SshSession::connect` takes a `tokio::runtime::Handle`,
      keeps the `JoinHandle`, and the spawned block owns `status`. `Send`
      verified by probe (research §1): no fixes needed.
- [x] Per-connection `JoinSet` (or `CancellationToken`) owning every task a
      session spawns (exec readers, SFTP workers, child shell pumps,
      tunnels), aborted when `run_async` ends: on a shared runtime they no
      longer die with a private runtime.
- [x] Head-of-line fix: wrap the session in `Arc<client::Handle<_>>`
      (`authenticate*` before wrapping) and spawn channel opens (Scroll,
      Exec, OpenSftp, OpenShell, direct-tcpip) into the `JoinSet`; keep only
      Write/Resize/Close and the read arm inline in the `select!` loop.
      Keep Write/Resize on the single command channel (ordering).
- [x] Blocking work out of async: `load_private_key` via `spawn_blocking`
      (and decrypt once, not twice on failure); `trust_pending_host_key`
      known_hosts write as an async request; `close` no longer joins on the
      GUI thread (send `Close`, keep the `JoinHandle`).
- [x] `exec`, SFTP requests, tunnel create/stop, paste upload: `oneshot` +
      `tokio::time::timeout` (same timeouts, research §3c table), exposed as
      `async fn` and callback FFI; delete `receive_sftp` and the unused
      `SshSession::sftp_*` convenience wrappers. `tunnel_stats` reads a
      shared counters map directly (no command loop round trip).
- [x] Delete `TmuxScrollPump`/`drain_pump` and their tests (no production
      caller).
- [x] SFTP worker: keep metadata ops sequential (rename-then-list ordering);
      route upload/download/paste to transfer-slot clients so a long upload
      cannot block listing.
- [x] Output and status as streams: `scampi_ssh_set_notify(handle, cb,
      ctx)`; wake-up after `output.send` (`lib.rs:1438` main, `:2049` child)
      with flag + callback (GUI clears the flag before draining). Status
      event after each status store; host-key-pending and passphrase carried
      in the ERROR status event, not emitted earlier. GUI drains output
      before acting on a status change (today the last bytes before EOF can
      be lost, `terminal_widget.cpp:510-545`).
- [x] Transfers: `scampi_sftp_transfer_start(…, cb, ctx)` completes with the
      final snapshot; progress as coalesced wake-ups from `set_total`/
      `add_transferred`; cancel through `ScampiRequest` → `progress.cancel()`.
      Delete `scampi_sftp_transfer_wait` (50 ms sleep loop up to 30 min) and
      the 100 ms status poll. Move the `sftp_factory.open()` loop into the
      request; no std `Mutex` held across `.await`.
- [x] Cancelled SFTP mutations may still complete server-side: the browser
      refreshes the listing after a cancel.
- [x] `scampi_ssh_record_host_fingerprint` as an async request (done in the
      Phase 3 wave).
- [x] Qt: the owning `TerminalWidget` is the per-handle event sink (it already
      emits `connectionStateChanged`, `passphraseRequired`, `connectionFailed`);
      `notifySession` posts a queued drain, then status/error are re-read.
      There is no separate signal QObject: one widget owns one handle, and the
      SFTP-only hidden tab keeps the same ownership. "Wait until connected"
      uses `connectionStateChanged`.
- [x] SFTP browser ops, tunnel dialog, terminal exec/paste as coroutines;
      remove the remaining QtConcurrent uses (`sftp_browser.cpp:959,1567`,
      `terminal_tab.cpp:661`, `terminal_widget.cpp:1422`).
- [x] `tests/fake_server.rs` and `tests/live.rs` to
      `#[tokio::test(flavor = "multi_thread")]` with `Handle::current()`;
      replace the polling helpers with the notify callback or timeout loops.

Acceptance: with the fake server delaying SFTP replies, the browser and the
terminal stay responsive; N sessions use no per-session OS thread; idle tabs
run no 16 ms timer.

## Phase 5 — reachability, network, cleanup

Files: `crates/scampi-{reachability,network,bridge}`, `apps/desktop/
{main_window,dashboard,rdp_widget}.cpp`, `apps/desktop/CMakeLists.txt`,
`CMakeLists.txt`.

- [x] Reachability: `handle.spawn(schedule(...))`, drop the thread/runtime;
      `Drop` sends `Stop` and aborts (no join on the GUI thread). Coalesced
      wake-up at the `events.send` site (`lib.rs:203`) +
      `scampi_reachability_set_notify`; GUI drains with
      `scampi_reachability_poll` (generation filter stays there); remove the
      std `Mutex` wrapper in the bridge and the 1 s timer
      (`main_window.cpp:242-245`). Tests to `start_paused` tokio tests. Keep
      the startup-perf Phase 1b semantics.
- [x] `scampi-network`: async `localapi_tailscale_status` (no per-call
      runtime, `lib.rs:335`); `run_command_with_timeout` on
      `tokio::process::Command` + `kill_on_drop` + `timeout` (drop the reader
      threads and the `wait-timeout` dep; tokio features `process`,
      `macros`); Windows/macOS collectors get timeouts too.
      `scampi_network_info`/`scampi_tailscale_status`/`scampi_tailscale_set`
      as callback FFI; `tailscale_down_sync` stays `block_on` at exit.
      `MainWindow` network refresh and Tailscale toggle as coroutines; the
      debounce timer stays.
- [x] RDP: kept the 2 s timeout, as the item allows. `scampi-rdp` supervises
      an external process and only exposes `scampi_rdp_running`; reporting
      exit would need a callback from the supervisor thread (a separate
      change). Stated in the progress notes.
- [x] Remove `Qt6::Concurrent` from both `find_package` and the link lists;
      no `QtConcurrent`/`QFutureWatcher` includes left.

Acceptance: `rg 'QtConcurrent' apps` is empty; `QFutureWatcher` remains only
inside the `BridgeRequest` adapter (Phase 2 decision: it resumes the coroutine
on the GUI thread). The only remaining timers are cursor blink, dashboard
spinner, session/stats/users refresh, network debounce/monitor and the RDP
supervision poll.

## Phase 6 — packaging and docs

- [x] Arch `PKGBUILD`: `depends += qcoro` only if the build links it
      dynamically; otherwise `makedepends`. Note it in `packaging/README.md`.
- [x] Windows: FetchContent builds QCoro from source; check `build.ps1` and
      `packaging/windows/README.md` (MSVC 2022 coroutine support).
- [x] Update the architecture notes (`plans/scampi-port/P0-architecture.md`
      or the crate docs) with the runtime/boundary contract.

Acceptance: `build.ps1` and `makepkg` both build; the app starts on both.

## Risks

- `scampi-ssh` (3k lines) is the largest change; `Send` issues or ordering
  changes between the command channel and output may surface only under the
  fake server tests.
- Snapshot ordering across concurrent flows; mitigated by the generation
  number.
- Coroutine lifetime bugs (destroyed `this`, dangling refs); mitigated by the
  QCoro rules and clang-tidy checks.
- Nested event loops from modal dialogs inside coroutines.
- Shutdown order: runtime must outlive the last callback; widgets must not
  receive callbacks after destruction (promise-based adapter avoids this).
- rusqlite 0.32 → 0.40 migration surprises **[verify]**.

## Out of scope

- A separate writer/reader pool split: one small pool + WAL + `busy_timeout`
  covers a single-user desktop DB.
- `tokio-rusqlite`: viable, but deadpool-sqlite was chosen for familiarity
  with `deadpool-postgres`.
- QML/QtQuick; the UI stays on Widgets.
- Making `scampi-terminal` async.
