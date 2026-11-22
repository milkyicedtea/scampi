# Async research for Phases 3–4 (scampi-ssh, keyring, reachability, network)

Probed 2026-11-20 by a research agent in a scratch copy of HEAD `eaa90b1`
(`git archive`); the repository was not modified. Line refs are against that
commit. Actionable items are folded into `async-runtime-tasks.md` Phases 3–5.

---

## 1. Send probe: `run_async` and its worker futures

### What was added (scratch copy only, appended to `crates/scampi-ssh/lib.rs`)

```rust
fn __probe_assert_send<T: Send>(_: &T) {}

fn __probe_send_checks(config: SshConfig, commands: tokio_mpsc::UnboundedReceiver<Command>,
    output: mpsc::Sender<Vec<u8>>, sftp_rx: tokio_mpsc::UnboundedReceiver<SftpRequest>,
    status: Arc<AtomicU8>, slots: WorkerSlots, channel: russh::Channel<client::Msg>,
    child: Box<ChildShell>, sftp: SftpSession,
    sftp_rx2: tokio_mpsc::UnboundedReceiver<SftpRequest>,
    sftp_rx3: tokio_mpsc::UnboundedReceiver<SftpRequest>) {
    let fut = async move { run_async(config, commands, output, sftp_rx, &status, slots).await };
    __probe_assert_send(&fut);
    __probe_assert_send(&child_shell_pump(channel, child));
    __probe_assert_send(&sftp_worker(sftp, sftp_rx2));
    __probe_assert_send(&sftp_error_worker(sftp_rx3, String::new()));
}

// The real Phase 4 shape: spawn on a multi-thread runtime handle ('static + Send).
fn __probe_spawn_on_handle(handle: tokio::runtime::Handle, config: SshConfig, /* … */
    status: Arc<AtomicU8>, error: Arc<SessionError>, slots: WorkerSlots)
    -> tokio::task::JoinHandle<()> {
    handle.spawn(async move {
        let result = run_async(config, commands, output, sftp_rx, &status, slots).await;
        if let Err(e) = result { store_error(&error, e.to_string()); }
    })
}

// russh handle/sftp/channel halves thread-safety
fn __probe_handle_traits(h: client::Handle<ClientHandler>, s: SftpSession, c: russh::Channel<client::Msg>) {
    fn sync<T: Send + Sync>(_: &T) {}
    sync(&h); sync(&s);
    let (r, w) = c.split();
    fn send<T: Send>(_: &T) {}
    send(&r); sync(&w);
}
async fn __probe_arc_handle(h: Arc<client::Handle<ClientHandler>>) {
    let h2 = h.clone();
    let t = tokio::spawn(async move {
        let _ = h2.channel_open_session().await;
        let _ = h2.channel_open_direct_tcpip("a", 1, "127.0.0.1", 0).await;
    });
    let _ = t.await;
    let _ = h.disconnect(Disconnect::ByApplication, "", "en").await;
}
```

### Result

`CARGO_TARGET_DIR=/tmp/scampi-probe-target cargo check -p scampi-ssh` →
`Finished dev profile … in 53.16s`, **no errors, no warnings**. `--tests` also clean.

- `run_async(...)` future: **Send** and, wrapped in an `async move` that owns
  `status`, **`'static`** → `Handle::spawn` type-checks. No offending types, no
  std `MutexGuard` held across an `.await` (all `lock()` sites in `run_async`
  /`check_server_key` are expression-scoped).
- `child_shell_pump`, `sftp_worker`, `sftp_error_worker`: Send (they are
  already `tokio::spawn`ed at `lib.rs:1172,1176,1301,1377`, which requires it).
- `client::Handle<ClientHandler>` and `SftpSession`: `Send + Sync`;
  `ChannelReadHalf: Send`, `ChannelWriteHalf: Send + Sync`.
- `client::Handle` is **not `Clone`** (only compiler error of the whole probe,
  from a deliberate extra check):
  ```
  error[E0599]: no method named `clone` found for struct `russh::client::Handle<H>` in the current scope
      --> crates/scampi-ssh/lib.rs:3132:71
       |
  3132 | fn __probe_handle_clone(h: client::Handle<ClientHandler>) { let _ = h.clone(); }
       |                                                                       ^^^^^ method not found in `russh::client::Handle<ClientHandler>`
  ```
  `Arc<client::Handle<_>>` works (the `channel_open_*` and `disconnect` methods
  take `&self`; checked with `__probe_arc_handle`). `authenticate*` take
  `&mut self`, so they must finish before the `Arc` wrap.

**Minimal change for Phase 4:** none needed for `Send`. Replace
`thread::Builder::spawn` + `run()`'s `new_current_thread().block_on`
(`lib.rs:604-617,1036-1081`) with `handle.spawn(async move { …run() body… })`,
store the `JoinHandle` instead of `std::thread::JoinHandle`, and make
`status: Arc<AtomicU8>` owned by the async block (it is borrowed by
`run_async` today: `lib.rs:1088`).

### Things the probe does NOT catch (blocking work inside async, fix in Phase 4)

On a shared multi-thread runtime these stall a worker thread rather than a
private one:

| Site | Blocking work | Fix |
|---|---|---|
| `lib.rs:1546` → `load_private_key` (`:1493-1521`) | sync file read + bcrypt-pbkdf key decryption (CPU, can be 100s of ms); on failure decrypts **twice** (`:1507`) | `tokio::task::spawn_blocking(move || load_private_key(&path, pp.as_deref())).await` |
| `lib.rs:967-971` `check_server_key` → `known_hosts::check_known_hosts[_path]` | sync read of `~/.ssh/known_hosts` | acceptable (small file) or `block_in_place`; `spawn_blocking` needs owned key/host — easy |
| `lib.rs:732-735` `trust_pending_host_key` | sync known_hosts **write**, called on the GUI thread from `scampi_ssh_trust_host` (bridge `:1728`) | make it `async fn` using `spawn_blocking`; FFI as request |
| `lib.rs:886-891` `SshSession::close` | `thread.join()` on the GUI thread: waits for `session.disconnect().await` and the whole worker to finish (`scampi_ssh_close`, bridge `:2347`) | send `Close`, keep `JoinHandle`; either fire-and-forget or expose `scampi_ssh_close(…, cb, ctx)` that awaits the `JoinHandle` with a timeout |

### Lifetime change to handle (semantics, not compile errors)

Today all tasks `tokio::spawn`ed by a session die when its private runtime is
dropped at the end of `run()` (doc comment `lib.rs:180-184` relies on it:
"parent runtime shutdown" marks children disconnected). On a shared runtime
they **outlive** `run_async`:

- `child_shell_pump` (`:1377`), exec readers (`:1268`), extra `sftp_worker`s
  (`:1301`), the main `sftp_worker`/`sftp_error_worker` (`:1172,1176`),
  tunnel listener/connection tasks (aborted explicitly at `:1449-1456`, OK).
- Fix: own a `tokio::task::JoinSet<()>` (or `tokio_util::sync::CancellationToken`)
  in `run_async`, spawn every per-connection task into it, `abort_all()` /
  drop it on exit. That reproduces "parent ends → children end" deterministically
  instead of depending on russh closing channels when the `Handle` drops
  **[INFERENCE: channels probably do return `None` from `wait()` once the session
  task ends, but the JoinSet makes it explicit and testable]**.

---

## 2. `keyring`: 4.x vs our 3.6 usage

### Our usage (`crates/scampi-credentials`)

- `Cargo.toml`: `keyring = "3.6"` (lock: 3.6.3), features per target:
  Linux `sync-secret-service` + `crypto-rust`; Windows `windows-native`;
  macOS `apple-native`.
- `lib.rs:13` `use keyring::Entry`; `Entry::new` (`:219,280`),
  `get_password`/`set_password`/`delete_credential`, read-back verify (`:291`).
- Windows legacy Python layout: `Entry::new_with_target` (`:241,247,263,266`)
  and `entry.get_credential().downcast_ref::<keyring::windows::WinCredential>()`
  (`:249-252,270-272`).

### keyring 4.x (latest 4.2.0, 2026-08-29) — primary sources

- docs.rs crate page <https://docs.rs/crate/keyring/latest>: 4.x is a thin
  wrapper; the API moved to `keyring-core ^1` and every store is a separate
  crate (`zbus-secret-service-keyring-store`, `dbus-secret-service-keyring-store`,
  `windows-native-keyring-store`, `apple-native-keyring-store`, …). README:
  apps that want control over stores "should not link directly against this
  crate … should take dependencies on the keyring-core crate and the specific
  credential stores".
- Features <https://docs.rs/crate/keyring/latest/features>: `default = v1`
  → apple-native/keychain + windows-native + **zbus**-secret-service. The 3.x
  feature names (`sync-secret-service`, `windows-native`, `apple-native`,
  `crypto-rust`) no longer exist.
- `keyring::v1::Entry` <https://docs.rs/keyring/latest/keyring/v1/struct.Entry.html>
  has only `new`, `store_status`, `set_password`, `set_secret`,
  `get_password`, `get_secret`, `delete_credential`. **No `new_with_target`,
  no `get_credential`** → our Windows legacy-Python path (`lib.rs:238-277`)
  cannot be expressed with `v1`; it would require `keyring-core` +
  `windows-native-keyring-store` directly.
- `keyring-core` `CredentialApi`
  <https://docs.rs/keyring-core/latest/keyring_core/api/trait.CredentialApi.html>:
  all methods are **synchronous** (`fn get_secret(&self) -> Result<Vec<u8>>`,
  `set_secret`, `delete_credential`, …). There is no async trait.
- `zbus-secret-service-keyring-store` 1.0.1
  <https://docs.rs/crate/zbus-secret-service-keyring-store/latest>: depends on
  `secret-service ^5` + `zbus ^5`; features `crypto-rust`/`crypto-openssl` or
  `rt-tokio-crypto-rust` etc. "If your application uses an asynchronous runtime,
  you should instead enable one of the four features that specify both which
  runtime…". Source (crate tarball 1.0.1, `src/service.rs:13`):
  `use secret_service::{EncryptionType, blocking::Item, blocking::SecretService};`
  → it calls the **blocking** secret-service API; the `rt-tokio-*` feature only
  selects the executor zbus blocks on.
- keyring 3.6.3 docs <https://docs.rs/keyring/3.6.3/keyring/index.html>: 3.6
  already offers `async-secret-service` (+`tokio`), likewise exposed through the
  synchronous `Entry` API. Same docs, Caveats: "for RPC-based credential stores
  such as the dbus-based Secret Service, accesses from multiple threads (and even
  the same thread very quickly) are not recommended, as they may cause the RPC
  mechanism to fail."

### Recommendation: **stay on 3.6 + `spawn_blocking`**

- Neither 3.6 nor 4.x has an async API; 4.x's zbus store is
  `secret_service::blocking` underneath. Migrating buys no real async backend
  and costs the Windows `new_with_target`/`WinCredential` legacy code
  (rewrite against `keyring-core` + `windows-native-keyring-store`).
- Keep `sync-secret-service` (libdbus). Do **not** switch to
  `async-secret-service`+`tokio` in 3.6 or `rt-tokio-*` in 4.x: those block on
  a zbus/tokio executor internally; calling them from a tokio worker risks
  "Cannot start a runtime from within a runtime" **[INFERENCE, not tested]**;
  from `spawn_blocking` they'd work but add nothing.
- Implementation for Phase 3: `scampi-credentials` gets `async fn` wrappers
  that run the existing sync `CredentialStore<SystemBackend>` calls inside
  `tokio::task::spawn_blocking`, **serialised through one
  `tokio::sync::Mutex<()>` / `Semaphore::new(1)`** (per the 3.6 caveat on
  concurrent D-Bus access; Phase 3 makes concurrent flows possible: connect +
  edit-dialog prefetch + Bitwarden sync). Optional `tokio::time::timeout`
  around the await for a locked keyring (the blocking thread keeps running;
  the caller gets an error and the UI stays usable). Keep the
  `CredentialBackend` trait sync; the `MemoryBackend` tests stay unchanged.
- Revisit 4.x only as a separate dependency-hygiene task (3.6 is no longer
  updated: last release 2025-07-27).

---

## 3. Phase 4 map: blocking points in `scampi-ssh` and their FFI users

Legend: "Hook" = where the result/output is produced today (std `mpsc` send /
atomic store) and where the async completion or wake-up would attach.

### 3a. Session lifecycle and status

| API (`crates/scampi-ssh/lib.rs`) | Blocks today | Async equivalent | Hook | FFI (`crates/scampi-bridge/lib.rs`) |
|---|---|---|---|---|
| `SshSession::connect` `:586-632` | spawns OS thread + runtime | `connect(config, handle: &Handle)` → `handle.spawn(...)`; still returns immediately in `CONNECTING` | n/a | `scampi_ssh_connect_json` `:1785` |
| status `:677` (atomics), set at `:1226` (CONNECTED), `:1063-1078` (DISCONNECTED/ERROR), child `:1376,1379,204-209` | GUI polls every 16 ms (`terminal_widget.cpp:341-343,492`) | event: `notify(Event::Status)` right after each store | after `status.store(...)` at `:1226`, `:1064`, `:1078`; `ChildShell::fail`/`drop` `:197-210`; `open_shell` failure `:660` | `scampi_ssh_status` `:1880`, `_error` `:1902`, `_error_kind` `:1914`, `_uses_tmux` `:1891` (stay sync getters) |
| pending host key (set in `check_server_key` `:983-1011`) | polled by error path | event `HostKeyPrompt` when `pending` is set (emit once status becomes ERROR, see ordering) | `:983`, `:1003` | `scampi_ssh_host_key_info` `:1701` |
| passphrase required (`ERROR_KIND_PASSPHRASE` `:1069`) | polled | event `PassphraseRequired` (or carried in Status event payload: kind) | `:1069` before `:1078` | `scampi_ssh_error_kind` |
| `trust_pending_host_key` `:718-737` | known_hosts write on GUI thread | `async fn`, `spawn_blocking` | — | `scampi_ssh_trust_host` `:1728` → request |
| `verified_host_key` `:708` | none (atomic slot) | stays sync; DB write moves to the async storage | — | `scampi_ssh_record_host_fingerprint` `:1748` (already listed as sync in this wave; DB part becomes async with Storage) |
| `close` `:886-891` | `thread.join()` on GUI thread | send `Close`; `JoinHandle` kept; optional async close request awaiting it with timeout | — | `scampi_ssh_close` `:2347` |
| `Drop` `:894-898` | none | unchanged (sends `Close`) | — | `scampi_ssh_free` `:2357` |

### 3b. Terminal output stream

| API | Today | Async | Hook |
|---|---|---|---|
| `SshSession::read` `:740-760` drains std `mpsc::Receiver<Vec<u8>>` into `pending` | GUI polls every 16 ms | keep `read` sync (drain) + register a wake-up callback per handle (contract invariant 5): `Arc<AtomicBool> pending` + `extern "C" fn(ctx)` | main shell: right after `output.send(data.to_vec())` at **`:1438`**; child: **`:2049`**. Pattern: `send` → `if !flag.swap(true) { cb(ctx) }`; GUI does `flag.store(false)` **before** draining (`read` loop) so no wake-up is lost |
| `write` `:762`, `resize` `:766`, `scroll` `:777` | non-blocking `UnboundedSender::send` | unchanged (sync, cheap) | — |

FFI: `scampi_ssh_read` `:1925`, `scampi_ssh_write` `:1941`,
`scampi_ssh_resize` `:1963`, `scampi_ssh_scroll` `:1980` stay sync; add
`scampi_ssh_set_notify(handle, cb, ctx)` (or pass it to connect/open_shell)
covering output + status + host key/passphrase events.

### 3c. Request/response operations (std `mpsc` + `recv_timeout`)

All become `oneshot::channel()` in the command enum and
`tokio::time::timeout(d, rx).await` in an `async fn`; the timeout values
move unchanged. Hook = the `reply.send(...)` site (becomes
`oneshot::Sender::send`, which is non-blocking and fine from the worker).

| API | Timeout | Reply sent at | FFI |
|---|---|---|---|
| `ExecClient::exec` `:351-362` | 15 s | `:1265,1285,1293` (exec output reader is a spawned task `:1268`) | `scampi_ssh_exec` `:1997` |
| `SftpFactory::open` `:372-380` | 30 s | `:1302,1305` | used inside `scampi_sftp_transfer_start` `:2134` (GUI thread, may block 30 s × slots) |
| `SftpClient::list` `:389` | 30 s | `:2118` | `scampi_sftp_list` `:2150` |
| `mkdir` `:398` | 30 s | `:2122` | `scampi_sftp_mkdir` `:2178` |
| `chmod` `:407` | 30 s | `:2133` | `scampi_sftp_chmod` `:2160` (also takes the `session` Mutex just to clone the client) |
| `rename` `:417` | 30 s | `:2137` | `scampi_sftp_rename` `:2224` |
| `delete` `:427` | 60 s | `:2141` | `scampi_sftp_delete` `:2241` |
| `create_file` `:437` | 30 s | `:2157` | `scampi_sftp_create_file` `:2188` |
| `symlink` `:447` | 30 s | `:2172` | `scampi_sftp_symlink` `:2204` |
| `upload` `:457` | 300 s | `:2186` | `scampi_sftp_upload` `:2251` |
| `download` `:467` | 300 s | `:2205` | `scampi_sftp_download` `:2268` |
| `upload_paste` `:479` | 300 s | `:2209` | `scampi_paste_upload` `:2009` |
| `SshSession::create_tunnel` `:844-862` | 15 s | `:1344,1347` | `scampi_ssh_create_tunnel` `:2290` |
| `stop_tunnel` `:864-876` | 5 s | `:1361,1363` | `scampi_ssh_stop_tunnel` `:2330` |
| `tunnel_stats` `:878-884` | 100 ms | `:1371` | `scampi_ssh_tunnel_stats` `:2307` |
| `receive_sftp` helper `:2600-2607` | — | delete; replaced by an `async fn recv_reply<T>(rx, d)` | — |
| `SftpRequest::fail` `:2609-2647` | — | same, on oneshot senders | — |

Convenience wrappers `SshSession::sftp_list/mkdir/rename/delete/upload/download`
(`:786-826`) are unused by the bridge (it calls `SftpClient` directly) — delete
rather than convert.

FFI shape: each becomes `ScampiRequest *scampi_sftp_xxx(handle, args…, cb, ctx)`
with the Phase 2 envelope; argument errors resolve asynchronously; the request
task clones the `SftpClient`/`ExecClient` (cheap `UnboundedSender` clones) so
it does not borrow the `ScampiSsh` across the await. Cancel = abort the request
task → the oneshot `Receiver` drops; the worker's `send` then fails silently
(same as a timeout today). For long SFTP ops the worker can additionally
`select!` on `reply.closed()` to stop early.

**Specific simplifications:**
- `tunnel_stats`: answer without the command loop — keep
  `tunnel_counters` in an `Arc<Mutex<HashMap<u16, Arc<TunnelCounters>>>>`
  shared with `SshSession`; FFI stays a sync atomic read (removes the 100 ms
  round trip and the head-of-line issue below).
- `scampi_sftp_transfer_start` (`:2103`): the `sftp_factory.open()` loop
  (`:2133-2135`) moves into the async request; the `transfer_clients` std
  Mutex must not be held across `.await` → use `tokio::sync::Mutex` or
  open-then-insert.

### 3d. Transfers

| API | Today | Async |
|---|---|---|
| `TransferProgress` `:272-318` (atomics) + `SftpRequest::Transfer` `:554,2211-2232` | fire-and-forget; GUI polls `scampi_sftp_transfer_status` every 100 ms (`sftp_browser.cpp:735-737`); `scampi_sftp_transfer_wait` `:2081-2100` **sleeps 50 ms in a loop up to 30 min on the calling thread** | `scampi_sftp_transfer_start(…, cb, ctx) -> ScampiRequest*` completing with the final `TransferSnapshot`; progress as coalesced wake-ups (flag + callback) from `add_transferred` (`:304`, called at `:2306,2358`) and `set_total` (`:300`); cancel via `scampi_request_cancel` → sets `progress.cancel()` (`:292`), loops at `:2291,2341` already honour it. Delete `scampi_sftp_transfer_wait`. Hook for completion: `progress.finish()`/`fail()` sites `:2218-2229` → replace with a `oneshot` in `SftpRequest::Transfer` |

### 3e. Tmux scroll pump

`TmuxScrollPump` (`:1869-1919`) + `drain_pump` (`:1921-1962`) spawn an OS
thread per burst (`:1907`). **No production caller**: `rg` over `crates/` and
`apps/` finds it (and `tmux_scroll_simple`, `wheel_event_bytes`,
`MouseModeTracker`) only inside `scampi-ssh/lib.rs` and its tests
(`:2825-2956`). Production scrolling goes `scampi_ssh_scroll` →
`Command::Scroll` → `tmux_scroll_command` in the worker (`:1249-1258`).
Recommendation: delete the pump and its tests (dead code) rather than port
it. If kept: `tokio::spawn` the drain loop with an async runner and keep the
`catch_unwind` via `FutureExt::catch_unwind`.

### 3f. Ordering hazards

1. **Head-of-line blocking in the main `select!` loop** (`:1236-1446`): the
   command arm awaits `session.channel_open_session()` inline for `Scroll`
   (`:1253`), `Exec` (`:1260-1262`), `OpenSftp` (`:1298`), `OpenShell`
   (`:1374`, includes pty+shell requests), and the tunnel arm awaits
   `channel_open_direct_tcpip` (`:1392-1399`). While those await, the loop
   reads no terminal output and processes no `Write`/`Resize`. A slow server
   reply freezes the terminal and delays every queued command (tunnel stats
   would hit its 100 ms timeout). Fix: wrap the session in
   `Arc<client::Handle<_>>` (probe shows it is Send+Sync and `&self` suffices)
   and `spawn` those opens into the connection's `JoinSet`; keep only
   `Write`/`Resize`/`Close` and the read arm inline.
2. **Write vs Resize ordering** is preserved by the single unbounded command
   channel; spawning Scroll off-loop changes nothing for them. Do not split
   Write/Resize into different channels.
3. **Status vs last output**: today `terminal_widget.cpp` handles
   `Disconnected`/`Error` without draining remaining output (`:510-545`), so
   bytes sent just before EOF can be lost. In the event model: GUI must drain
   `scampi_ssh_read` on every wake-up **before** acting on status. On the Rust
   side, emit the output wake-up before the status event (output is sent in the
   loop, status is stored after `run_async` returns — natural order is
   correct as long as both go through the same notify callback and the Qt
   adapter posts them as queued events to the same receiver, which preserves
   order).
4. **CONNECTED before first byte**: status is stored at `:1226` before the
   read loop, so a Status(Connected) event precedes any output. Keep the
   store/notify before `channel.split()`.
5. **Host-key/passphrase vs status ERROR**: the pending key is published in
   `check_server_key` (`:983-1011`) well before `run()` stores ERROR
   (`:1078`). Emit one event at ERROR carrying `error_kind` and
   "host key pending" so the GUI reads a consistent snapshot; don't emit a
   separate HostKeyPrompt earlier (the GUI would act while status is still
   CONNECTING).
6. **Exec readers outlive Close**: `Command::Exec` spawns a reader (`:1268`);
   after `Close` they finish when the session ends. On a shared runtime that
   only holds if the session's tasks are aborted/joined (see §1 lifetime).
7. **SFTP worker is sequential** (`:2085`): a 300 s `upload`/`paste` on the
   main client blocks `list`/`rename` behind it (browser freeze, even though
   off the GUI thread). Ordering guarantee (rename then list sees the rename)
   relies on this. Keep sequential for metadata ops; route upload/download/
   paste to the transfer-slot clients, or spawn per-request tasks over
   `Arc<SftpSession>` (Send+Sync) where ordering is not needed.
8. **Child shells forward non-terminal commands to the parent**
   (`:2039-2043`): exec/SFTP/tunnel requests from a child are queued behind
   the parent's command loop; fixing hazard 1 fixes this too.
9. **Request cancel vs worker side effects**: cancelling an SFTP mkdir/rename
   request only drops the reply; the operation may still complete on the
   server. The UI must refresh the listing after a cancel, not assume no-op.

### 3g. Tests

`crates/scampi-ssh/tests/fake_server.rs` builds its own `Runtime` (`:159-170`)
and polls with `wait_for`/`read_until` (`:212-240`); `#[test]` sync tests at
`:255+`. Phase 4: `#[tokio::test(flavor = "multi_thread")]`, pass
`Handle::current()` to `SshSession::connect`, replace polling helpers with the
notify callback or `tokio::time::timeout` loops.

---

## 4. `scampi-reachability` and `scampi-network`

### scampi-reachability (`crates/scampi-reachability/lib.rs`)

Today: `Reachability::with_checker` (`:77-90`) spawns thread
`scampi-reachability` running a current-thread runtime (`run`, `:129-141`);
`schedule` (`:147-182`) is already fully async (JoinSet round, Semaphore(8),
`interval` 20 s, `Update` restarts). Events go to a std `mpsc::Sender<(u64,
Event)>` (`:203`); `poll` (`:100-111`) filters by generation; GUI polls every
1 s (`main_window.cpp:242-245`, bridge `scampi_reachability_poll` `:1212`).
`Drop` joins the thread (`:120-127`). Checks: `check_tcp` (`:216`) and
`check_ssh` (`:241-265`) are async with 4 s timeouts — no blocking calls.

Changes:
1. `Reachability::new(handle: tokio::runtime::Handle)` (or `spawn_on`) →
   `handle.spawn(schedule(...))`; store the `JoinHandle`; remove the thread,
   `run()` and the per-instance runtime. `Drop`: send `Stop` and
   `abort()` the JoinHandle (no join on the GUI thread).
2. Push instead of poll: replace `mpsc::Sender<(u64, Event)>` with a sink:
   `Arc<dyn Fn(Event) + Send + Sync>` (bridge wraps the C callback + ctx), or
   keep the queue + coalesced wake-up (flag + callback) and let the GUI drain
   with `scampi_reachability_poll`. Coalesced wake-up is the closer fit to
   invariant 5 and keeps the generation filter in one place (`poll`). Hook:
   `start_round`'s `events.send(...)` at **`:203`**.
3. Generation filter: today applied at poll time (`:104-106`). With a direct
   callback, filter in the task before calling the sink (`generation ==
   shared.load()`), passing an `Arc<AtomicU64>` into `start_round`; this also
   stops late events from an aborted round reaching Qt.
4. Bridge: `scampi_reachability_new()` → uses the global runtime handle; add
   `scampi_reachability_set_notify(handle, cb, ctx)` (or pass in `new`);
   `scampi_reachability_update` (`:1189`) stays sync (non-blocking send).
   `ScampiReachability.inner: std::sync::Mutex<Reachability>` (`:1178`) can go
   (`update`/`poll` take `&self`).
5. Tests (`:285-458`) use `with_checker` + `test-util`; switch to
   `#[tokio::test(start_paused = true)]` with `Handle::current()`.
6. Qt: drop `m_reachabilityTimer` (`main_window.cpp:242-245`);
   `pollReachability` becomes the slot for the queued wake-up.

### scampi-network (`crates/scampi-network/lib.rs`)

Blocking points:
- `localapi_tailscale_status` `:334-370`: builds a current-thread runtime per
  call (`:335`) and `block_on`s `LocalApi::status()` with 5 s timeout. →
  `async fn`, just `.await` the timeout (no runtime).
- `run_command_with_timeout` `:379-413`: `std::process::Command` + two reader
  threads (`:384,389`) + `wait_timeout` crate. → `tokio::process::Command`
  with `kill_on_drop(true)`, `tokio::time::timeout(d, cmd.output())`; drop
  `wait-timeout` dep and the reader threads. Needs tokio features
  `process`, `macros` (currently `["rt","net","time"]`).
- `cli_tailscale_status` `:415`, `tailscale_status` `:428`,
  `run_tailscale_cli[_timeout]` `:451-483`, `tailscale_set` `:490`,
  `collect_netinfo` `:679-717` (Linux `ip -j addr` / `ip -j route`),
  `collect_windows_netinfo` `:534` (powershell, no timeout today),
  `collect_macos_netinfo` `:602` (route/ifconfig, no timeout) → `async fn`.
- `default_local_ip` `:225-232`: std `UdpSocket` bind+connect — no network
  I/O (UDP connect only selects a route), fine sync; or
  `tokio::net::UdpSocket` for uniformity.
- `tailscale_socket_path` `:323` (`Path::exists`), `command_in_path` `:372`:
  cheap stat calls, fine inside async.
- `tailscale_set_with` / `tailscale_down_sync_with` (`:495,526`) take sync
  runner closures for tests → make the runner `async` (`F: FnOnce(&[&str]) ->
  Fut`) or keep the pure classification part sync and test that.
- `tailscale_down_sync` `:522`: stays sync per plan ("Stays synchronous"),
  implemented as `runtime().block_on(tailscale_down())` from the Qt thread at
  exit (invariant 7: never from a runtime thread).

Bridge (`:1155-1176`): `scampi_network_info`, `scampi_tailscale_status`,
`scampi_tailscale_set` become `ScampiRequest*`-returning callback functions;
`scampi_tailscale_down_sync` stays sync. Tests `hung_command_is_killed_at_the_timeout`
/ `fast_command_returns_its_output` (`:811-830`) → `#[tokio::test]`. Qt:
`main_window.cpp:1852` (QtConcurrent network refresh) and `:1569`
(tailscale) become coroutines; existing debounce/coalescing timers
(`m_networkDebounce`, `main_window.cpp:255-263`) stay.

---

## Outcome (2026-11-21)

- §1 Send probe: no fixes were needed; `run_async` and the per-session tasks
  spawn on the bridge `Handle`. The lifetime hazard was handled with a
  per-connection `JoinSet` (`TaskScope`), and the head-of-line hazard with
  `Arc<client::Handle<_>>` + spawned channel opens. A fake-server test
  (700 ms channel-open delay) pins it.
- §2 keyring: stayed on `keyring` 3.6 with `spawn_blocking` and one permit;
  no 4.x migration.
- §3 map: all listed `std::mpsc + recv_timeout` calls became `oneshot` +
  `tokio::time::timeout` with the same durations; `receive_sftp`,
  `scampi_sftp_transfer_wait`, `TmuxScrollPump`/`drain_pump` and the unused
  `SshSession::sftp_*` wrappers are deleted. `tunnel_stats` reads shared
  counters (no command round trip); upload/download/paste use a reserved pool
  slot.
- §4 reachability/network: `Handle`-based, push wake-ups, no per-call runtime;
  `run_command_with_timeout` uses `tokio::process` + `kill_on_drop`, dropping
  `wait-timeout`.
