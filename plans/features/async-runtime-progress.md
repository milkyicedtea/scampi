# Async runtime — progress

## 2026-11-20

- Assessment of deadpool-sqlite + async Rust + async Qt. Decisions agreed:
  deadpool-sqlite 0.14 with rusqlite 0.40; fully async Rust on one shared
  tokio runtime (exceptions: terminal, pure helpers, startup settings load,
  shutdown `tailscaleDownSync`, RDP process supervision); callback FFI
  completing `QPromise`; QCoro 0.13 coroutines for one-shot results; signals
  for streams; QtConcurrent removed.
- Why QCoro over plain `QFuture::then`: ~60 GUI-thread call sites move from
  sync code to async; coroutines keep the flows linear (connect, edit,
  delete, import), and `QCoro::Test` covers the UI tests. One consumption
  convention only.
- Why not QtConcurrent: it only moves blocking FFI calls onto Qt's global
  pool; SFTP calls with 15–30 s `recv_timeout` park pool threads (default
  size = cores). Once Rust is async nothing is left for it.
- Facts checked:
  - deadpool-sqlite versions → rusqlite: 0.14 → ^0.40, 0.13 → ^0.38,
    0.12 → ^0.37, 0.9 → ^0.32.1. Only rusqlite depends on `libsqlite3-sys`
    (0.30.1 today), so the `links` single-version rule does not conflict.
  - QCoro 0.13.0 (2026-02-13) fixed a QFuture-wrapper leak on task
    destruction and FetchContent include paths; Arch `extra/qcoro 0.13.0`;
    repo already requires CMake 3.24 (`FIND_PACKAGE_ARGS` available).
  - Local toolchain: Qt 6.12.0, GCC 16.2.1, Clang 23.1.5. Exceptions are
    enabled (existing `catch` blocks).
  - `scampi-ssh` has no `Rc`/`RefCell`; inner tasks already use
    `tokio::spawn` (requires `Send`).
  - Existing bug found: `--db` reaches only `scampi_snapshot`; mutations go
    to the default DB via `open_default_storage()`.
- Not verified (needs a build): rusqlite 0.40 API breaks, `Send`-ness of
  `scampi-ssh`'s top-level future, `keyring` 4.x API.
- Status: plan only. No code changed.

## 2026-11-20 (wave 1: Phases 1–2)

- Three agents in parallel against a written FFI contract (Rust side, Qt
  side, research). Research report kept as `async-runtime-research.md`; its
  findings are folded into Phases 3–5 (`Send` verified for `run_async`; stay
  on keyring 3.6; per-connection `JoinSet`; head-of-line fix in the SSH
  `select!` loop; output/status wake-up hooks; delete `TmuxScrollPump` and
  `scampi_sftp_transfer_wait`).
- Phase 1 done: rusqlite 0.40 (no source changes needed), deadpool-sqlite
  0.14 async `Storage`, `ops.rs`, WAL/NORMAL/busy_timeout, N+1 removed, CLI
  async. Found and fixed: deadpool panics when the last pool handle drops
  outside a runtime (hit by re-init on the Qt thread); `Storage` enters its
  runtime on drop, pinned by a test.
- Phase 2 done: shared runtime, replaceable state via `scampi_init`, request
  machinery with contract tests, DB FFI async, QCoro 0.13 (system package on
  Arch), `BridgeRequest<T>` awaitable, `MainWindow` DB flows as coroutines.
  Deviations from the plan recorded in the task list (awaitable instead of
  bare `QFuture`, `QCoro6::` targets, last session without init).
- Verified: `just build`, `just test` (all Rust suites + `scampi_ui_tests`
  pass), `just lint` (clippy, clang-tidy, clazy clean). `scampi-cli
  list`/`migrate` run on empty temp dirs. `scampi --crud-smoke-test --db
  <tmp>/custom.db` writes only `custom.db` (no default `scampi.db`): the
  `--db` bug is fixed.
- Open: pool not closed at exit (WAL files left; harmless), QCoro install
  rules on the source fallback (Phase 6). Next: Phase 3.

## 2026-11-20 (wave 2: Phase 3)

- Three agents against a fixed FFI + C++ wrapper contract (Rust; Qt
  `MainWindow`/bridge; Qt dialogs + tests). `scampi-storage` ownership was
  extended mid-wave for `Storage::close()`: dropping the pool only closes
  connections in fire-and-forget blocking tasks, so the process could exit
  before the WAL checkpoint.
- Done: async keyring (`Keyring<B>`, single permit, 60 s timeout), async
  Bitwarden over `tokio::process`, async XPipe/keys/settings patch/host
  fingerprint FFI, `scampi_shutdown`; `MainWindow` connect/edit/delete/RDP/
  XPipe/auto-sync/settings flows and four dialogs as coroutines; QtConcurrent
  gone from Bitwarden paths. Settings writes are ordered (Rust lock + C++
  queue; close waits for the in-flight write first).
- Behaviour changes (user-visible): edit aborts with a warning when the
  keyring cannot be read (prevents wiping a stored passphrase on save);
  keyring read/write/delete failures now toast instead of being silent; key
  manager warns on keyring failure; open-all/session restore open
  connections one at a time; a keyring timeout aborts a Bitwarden sync.
- Verified: `just build`, `just test` (all Rust suites incl. new
  `scampi-credentials/tests/keyring.rs`, `scampi-bitwarden/tests/cli.rs`,
  bridge shutdown/settings/XPipe tests; `scampi_ui_tests` incl.
  `bitwardenDialogSyncDoesNotBlock`), `just lint`. Offscreen smoke tests
  (`--crud/--settings/--key/--json/--smoke-test`) pass; no `-wal`/`-shm`
  left after exit.
- Next: Phase 4 (`scampi-ssh` on the shared runtime).

## 2026-11-21 (wave 3: Phases 4–6)

- Phase 4 done: `scampi-ssh` sessions are one task on the bridge runtime
  (`SshSession::connect(config, &Handle, Option<Notify>)`), no per-session
  thread or runtime. A per-connection `TaskScope` (a `JoinSet`) owns every
  spawned task and aborts it when `run_async` ends, reproducing the old
  private-runtime lifetime. The authenticated handle is wrapped in
  `Arc<client::Handle<_>>` after `authenticate*`; Scroll/Exec/OpenSftp/
  OpenShell/direct-tcpip opens run in the scope, so a delayed channel open no
  longer freezes terminal I/O (regression test with a 700 ms server delay).
  Key loading is `spawn_blocking` and decrypts once. `close()` sends `Close`
  and returns; no join on the GUI thread. `trust_pending_host_key` is an async
  request; `tunnel_stats` reads shared counters directly.
- `scampi-ssh` request API is async end to end: `oneshot` replies with
  `tokio::time::timeout` (same durations), async `ExecClient`/`SftpClient`/
  `SftpFactory`/`TunnelClient`; `scampi_sftp_transfer_wait` and the unused
  `SshSession::sftp_*` wrappers are gone; `TmuxScrollPump`/`drain_pump` and
  their tests deleted.
- Streams: `Event::{Output, Status}` through one coalesced `Wake` per handle.
  `scampi_ssh_read` clears the pending flag before draining, so output queued
  during a drain re-posts instead of being lost; the GUI drains before acting
  on a status change. `scampi_ssh_connect_json`/`_open_shell` take the notify
  callback at creation.
- Transfers: `scampi_sftp_transfer_start` completes with the final snapshot;
  progress wake-ups are coalesced; `sftp_transfer_cancel` still sets the
  atomic. Paste/plain upload/download use a reserved pooled SFTP slot so a
  long one cannot block the metadata worker (rename-then-list ordering kept).
- Bridge lifetime: `ScampiSsh`/`ScampiTransfer` free their wake callback under
  a lock before dropping, so C++ may destroy the `ctx` right after
  `scampi_ssh_free`/`scampi_sftp_transfer_free`.
- Qt: terminal output is event-driven (16 ms poll removed; cursor blink timer
  stays). Paste upload, terminal stats/users/OS exec, SFTP list and mutations,
  recursive upload/download, tunnel create/stop are coroutines with
  `QPointer` guards; the SFTP transfer table is fed by progress wake-ups (100
  ms poll removed); QtConcurrent is gone from the build.
- Phase 5 done: reachability runs on the shared runtime (`Reachability::new(&
  Handle, Option<Notify>)`, `Drop` aborts, no join), generation filtering stays
  in `poll`, and `scampi_reachability_poll` clears the wake flag before
  draining. `scampi-network` is async (`tokio::process` with `kill_on_drop`
  and timeouts); `wait-timeout` and the reader threads are gone;
  `tailscale_down_sync` remains a `block_on` for shutdown. Network/Tailscale
  FFI is request-based; `MainWindow::refreshNetwork`/`toggleTailscale` are
  coroutines and the 1 s reachability timer is gone.
- Phase 6 done: CMake 3.28 (QCoro `EXCLUDE_FROM_ALL`), Arch `depends += qcoro`,
  Windows/macOS packaging notes, runtime/boundary contract added to
  `plans/scampi-port/P0-architecture.md`.
- Verified: `just build`, `just test` (all Rust suites incl. the new
  `slow_channel_open_keeps_terminal_output_flowing` and
  `output_posts_a_wakeup`; `scampi_ui_tests`), `just lint` (clippy,
  clang-tidy, clazy clean), `cargo fmt --check`, `clang-format --dry-run`.

## 2026-11-22

- Badge reacts to failed attempts: `ERROR_KIND_UNREACHABLE` covers transport
  failures (DNS, refused, timeout, no route, jump host, direct-tcpip) but not
  authentication or host-key failures. The SSH widget emits
  `connectionUnreachable`, RDP emits `sessionFailed` for the same effect;
  `MainWindow::markConnectionReachability` writes the sidebar map and the
  dashboard at once, and a successful SSH connect marks the row reachable.
  The next 20 s reachability round stays authoritative, so a transient
  failure corrects itself. Covered by
  `terminalReportsUnreachableTransport` (port 1: refused) and the
  `wrong_password...` assertion (auth failures keep the badge).
