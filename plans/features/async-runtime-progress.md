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
