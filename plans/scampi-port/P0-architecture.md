# P0 — Architecture blockers

Answer under `## Answers` using the same numbers. Leave an answer blank to accept the default.

## Questions

1. Must the UI be a literal Qt Widgets port? Options: (a) Rust core + thin C++ Qt Widgets/QtWebEngine shim; (b) pure-Rust UI in QML; (c) Tauri/web UI; (d) Slint/iced/egui/GTK4 rewrite. Which is allowed, and is C++ in the UI layer acceptable? Default: (a) if pixel parity is mandatory; otherwise (b) or (c).

2. If the UI must be pure Rust: which toolkit — QML via cxx-qt/qmetaobject, Tauri, Slint, iced/egui, or GTK4? Default: QML + QtWebEngine if Qt is required; Tauri otherwise.

3. Terminal engine: keep xterm.js 5.5 in a webview, or move to a native Rust emulator (`wezterm-term`, `alacritty_terminal`, `vte`)? Default: keep xterm.js; native terminal only if the webview must be removed.

4. Target platforms: Linux X11 + Wayland, Windows 10/11, macOS? Default: Linux + Windows; macOS out of scope unless requested.

5. Must the app run under Flatpak/Snap? This affects raw netlink, `sudo`/`pkexec`, Tailscale CLI, keyring, SSH keys, and portals. Default: native packages first; no sandbox guarantees.

6. Must the Rust binary read/write the same SQLite DB, keyring entries, settings, `device_id`, `known_hosts`, and `last_session.json` as Python, with rollback? Default: same schema and keys; one-way migration with backup; no rollback guarantee.

7. Is “1:1” bug-for-bug, or feature parity with a documented fix list? Default: parity plus explicit security/correctness fixes.

8. SSH stack: `russh`, `ssh2`/libssh2, or shelling out to OpenSSH? Default: `russh` + `russh-sftp`, with a spike for known_hosts and agent parity.

9. RDP: keep external `xfreerdp`/`mstsc`, or embed a native Rust RDP client (IronRDP)? Default: external clients; embedding changes the tab/process model and is a separate product.

10. Bitwarden: reimplement the E2E client, or call the official `bw` CLI? Default: reimplement; the CLI changes session/auth semantics and is not 1:1.

11. Keyring: must existing KWallet entries remain readable? Rust `keyring` covers Secret Service and Windows Credential Manager more readily than KWallet’s native API. Default: guarantee Secret Service + Windows CM; spike KWallet.

12. Settings: migrate QSettings INI/registry into TOML/JSON, and must Rust read and write the same file as Python? Default: read old QSettings once, migrate to TOML, never dual-write.

13. Packaging: Linux tarball/DEB/AUR/AppImage/Flatpak; Windows MSI/NSIS/portable plus shortcuts and ARP entry? Default: Linux tarball + `.desktop`; Windows installer + portable exe.

14. Acceptance: which real smoke scenarios must pass on both OSes? Default: SSH TUI, tmux scroll, paste upload, SFTP queue, RDP, Bitwarden sync, keyring unavailable, Windows shortcuts.

## Answers

1. The UI doesn't have to be a literal Qt Widgets port. Options (b) or (c) are acceptable, with a preference for Tauri. Option (a) is valid, but C++ Qt Widgets is unsafe due to the nature of C++, and is much harder to read/maintain than a TypeScript ui, also unsafe. QML is acceptable as it is pure Rust, but Qt's general license and least maintainability makes it slightly less preferable than Tauri.
2. Read above and judge accordingly.
3. A native rust terminal emulator is preferred, even when using Tauri as UI (if possible). This is mostly out of performance concerns, as well as maturity of the ecosystem. If a native rust emulator IS possible, I would love use alacritty. If not, wezterm is my second choice. If neither is possible, ghostty-web (wasm) and xterm.js are acceptable.
4. Main platform is Linux. Windows support is appreciated, but secondary. MacOS is not a priority at all.
5. Native packages preferred. Flatpak/Snap support can be added later.
6. The Rust port doesn't have to read/write the same SQLite DB, but it should be able to import the data from the Python version. Rollback is not required, but a backup should be made before migration.
7. Parity plus explicit security/correctness fixes.
8. For ssh, `russh` + `russh-sftp` is preferred as they are async by default and require no other dependency. Shelling out to OpenSSH (ssh2) is acceptable if the other options are not feasible.
9. IronRDP is preferred (would be the coolest option honestly), but if it is not feasible, external clients are acceptable. In particular, xfreerdp is preferred on Linux, and wfreerdp is preferred on Windows. IronRDP is preferred because it would allow for a more seamless experience, as well as better integration with the rest of the application. If freerdp is used but not compatible with Windows, then mstsc is acceptable.
10. If Bitwarden official CLI supports self-hosted Bitwarden, as well as cloud servers and Vaultwarden servers, then it should be used. If it does not, then reimplementing the E2E client is acceptable. The official CLI is preferred because it is more likely to be maintained and updated, as well as being more secure. If the official CLI is used, then it should be wrapped in a Rust API for easier integration with the rest of the application.
11. Secret Service + Windows CM is preferred, but KWallet support is appreciated. If KWallet support is not feasible, then it is acceptable to not support it. The keyring should be able to read/write the same entries as the Python version, but it does not have to be 1:1. The keyring should be able to import/export entries from/to the Python version.
12. Migrate QSettings INI/registry into TOML/JSON, and Rust should read the same file as Python. Dual-write is not required, but a backup should be made before migration.
13. Linux tarball + `.desktop` is preferred, but DEB/AUR/AppImage/Flatpak support is appreciated. Windows MSI/NSIS/portable plus shortcuts and ARP entry is preferred, but portable exe is acceptable. The packaging should be able to import/export settings from/to the Python version.
14. The following smoke scenarios must pass on both OSes: SSH TUI, tmux scroll, paste upload, SFTP queue, RDP, Bitwarden sync, keyring unavailable, Windows shortcuts.
## Runtime and FFI boundary (async runtime)

- **One runtime.** `scampi-bridge::request` owns a process-wide multi-thread
  tokio runtime (2–4 `scampi-rt` workers). Every I/O crate takes `&Handle` or
  `spawn`s on it: storage (`deadpool-sqlite`), keyring (`spawn_blocking`,
  serialized), Bitwarden, XPipe, SSH sessions, reachability, network. No crate
  owns a runtime and no GUI thread performs I/O. Exceptions: terminal emulator
  and pure helpers, startup settings read, `tailscaleDownSync` at exit (a
  `block_on` from the Qt thread only), RDP process supervision (external
  process, 2 s status timer).
- **Requests.** Every async FFI call returns a `ScampiRequest*` and reports
  exactly once through `ScampiCallback` (done / cancelled / panic), always from
  a runtime thread, never inline. Results are `{ok, value, error}` envelopes;
  no exceptions cross the boundary. `scampi_request_cancel` is best effort.
- **Streams.** Terminal output, reachability events and transfer progress use
  a coalesced `ScampiNotify`: Rust sets a pending flag, calls the C callback at
  most once per batch, and the drain call (`scampi_ssh_read`,
  `scampi_reachability_poll`, `scampi_sftp_transfer_status`) clears the flag
  **before** reading. The GUI never polls on a timer and must drain before
  acting on a status change. Freeing the handle clears the callback under a
  lock, which is the barrier that lets C++ destroy `ctx` immediately after.
- **Lifetime.** Per-session work is owned by a task scope (`JoinSet`) aborted
  when the session ends. Request tasks copy the clients/handles (clones of
  channels) they need before the FFI call returns, so freeing a handle never
  invalidates an in-flight request.
- **Qt.** One-shot results are awaited in `QCoro::Task` coroutines through
  `BridgeRequest<T>` (which owns its `QFutureWatcher` and resumes on the GUI
  thread). Long member coroutines hold a `QPointer` and check it after every
  `co_await`; parameters are by value; user-triggered actions have a busy
  state. Snapshots carry a generation and older ones are dropped.
