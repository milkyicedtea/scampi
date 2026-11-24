# Scampi desktop UI — progress

## 2026-11-04

- Added `crates/scampi-bridge` as a Rust `staticlib` consumed by the C++ Qt UI.
- Added the first Qt Widgets shell: sidebar, dashboard, theme switch, status bar.
- The UI reads `scampi.db` through the C ABI; it never talks to SQLite directly.
- Verified with:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
QT_QPA_PLATFORM=offscreen ./build/apps/desktop/scampi --smoke-test \
  --db /tmp/.../Scampi/scampi.db
```

Output against the migrated Python data: `connections: 1`.

## 2026-11-04 (later)

- Added `scampi-credentials` using the OS keyring with legacy `remmona` fallback.
- Added settings load/save through the C ABI; theme, window size, and splitter persist.
- Added interactive host-key acceptance and `known_hosts` learning; changed keys stay blocked.
- Verified `--settings-smoke-test` (light theme, 1111×777, save/reload, keyring read) and
  `--terminal-smoke-test` (80 cells, first `h`).

## 2026-11-04 (CRUD)

- Added storage CRUD for connections and groups, duplicate, pin, move-to-group.
- Added `ConnectionDialog` for SSH/RDP fields, auth, key path, passphrase, pin, RDP options.
- Sidebar now has an add button and context menus for connect/edit/duplicate/pin/move/delete.
- Added close confirmation, `last_session.json` save, and startup restore.
- Verified `--crud-smoke-test`:
  `created 1 → updated → duplicated 2 → group 1 → pinned/group 1/1 → last session 1 → remaining 0`.

## 2026-11-04 (terminal UX)

- Terminal selection is viewport-based with copy-on-select, Ctrl+Shift+C, context menu,
  and bracketed paste on Ctrl+Shift+V/menu paste.
- Mouse reporting supports SGR and X10 click/drag/motion/wheel when the remote app
  requests it; Shift forces local selection.
- tmux sessions attach with `tmux new-session -As scampi-{connection_id}`; wheel
  scroll is routed to tmux copy-mode on a separate exec channel, falling back to
  local scrollback when tmux is absent.
- Added a tmux command-format unit test and `scampi_ssh_scroll` C ABI.

## 2026-11-04 (SFTP + tunnels)

- Added `russh-sftp` worker in `scampi-ssh`: list, mkdir, rename, recursive delete,
  upload, download. SFTP uses the same authenticated session as the terminal.
- Added the dual-pane `SftpBrowserWidget`: local/remote navigation, upload, download,
  mkdir, rename, delete; remote operations run through `QtConcurrent`.
- Added SSH local port forwarding in `scampi-ssh`: loopback listener, direct-tcpip
  channel, bidirectional copy, start/stop commands.
- Added `TunnelDialog`: pick an active SSH session, local port (0 = automatic),
  remote host/port, active tunnel table, remove.
- Build and Rust tests pass. Live SFTP/tunnel tests require a reachable SSH host
  and are not covered by the offscreen smoke test.

## 2026-11-04 (dashboard/reachability/network)

- Added `scampi-network`: `ip -j addr`/default-route parsing, LAN/VPN selection,
  gateway/metric rules, UDP fallback, tests.
- Added `scampi-reachability`: background 20s checks, max 8 concurrent, SSH
  unauthenticated handshake with fingerprint comparison, TCP checks for RDP.
- Sidebar: reachability badge (green/red/peach), active-session dot, offline name
  color, Online filter, group counts.
- Dashboard: SESSIONI APERTE, PREFERITI, RAGGIUNGIBILI, DA CONTROLLARE sections;
  session durations; LAN/VPN strip.
- Last connection errors are written to `last_error` and shown in DA CONTROLLARE;
  successful SSH connections clear them.
- Network/reachability tests: 3 passed. Offscreen UI smoke passes with an empty DB.
- Tailscale and netlink-triggered immediate checks are still pending.

## 2026-11-04 (RDP + Bitwarden)

- Added `scampi-rdp`: FreeRDP discovery, argument-file password handoff on
  `/dev/shm` (0600), log tail, exit classification, stop/free.
- Added `RDPWidget` tab and MainWindow dispatch; RDP sessions are external windows.
- Added `scampi-bitwarden`: official `bw` CLI wrapper (cloud/Vaultwarden),
  stdin password, `BW_SESSION` env, item list/create/edit/delete, local push/pull.
- Added `BitwardenDialog` with cloud/self-hosted mode and manual sync.
- Added the `Sincronizzazione` menu.
- Verification: 20 Rust tests, clippy clean, UI smoke pass.
- `xfreerdp` and `bw` are not installed in this environment, so live RDP and
  Bitwarden sync were not exercised. RDP classification has unit tests; the
  Bitwarden CLI path remains untested against a real vault.

## 2026-11-05 (single-source icons)

- Removed the stale duplicate `apps/desktop/resources/scampi.svg` and
  `scampi.ico` copies.
- `resources.qrc` now aliases `../../assets/scampi.svg` as
  `:/resources/scampi.svg`.
- `resources/scampi.rc.in` now embeds `@CMAKE_SOURCE_DIR@/assets/scampi.ico`.
- Linux install already used `assets/scampi.svg`; Arch, CMake, and Windows builds
  now all pick up icon edits from `assets/` with no copy step.
- Verified by touching both assets and rebuilding: CMake reran `rcc`, rebuilt
  `qrc_resources.cpp`, and relinked `scampi`. The generated resource still
  contains `:/resources/scampi.svg`.

## 2026-11-05 (system Tailscale)

- Added `TailscaleStatus` to `scampi-network`: `available`, `state`
  (`running`/`stopped`/`needs_login`/`unknown`), and IPv4.
- Status reading uses `tailscale-localapi` against the system
  `/var/run/tailscale/tailscaled.sock` (5 s timeout), with a five-second
  `tailscale status --json` CLI fallback.
- Added a dashboard Tailscale chip with state/IP and click-to-toggle. Clicking
  calls `tailscale up`/`down` off the UI thread.
- Commands run as the current user, never via `sudo`/`pkexec`. This relies on
  Tailscale operator access (`sudo tailscale set --operator=$USER`, one-time);
  permission errors surface a matching hint. `up` is run with no flags.
- `needs_login` shows a message instead of launching a browser/login flow.
- Auto-down on exit is intentionally not wired yet.
- Verified locally:
  - `scampi --tailscale-smoke-test` → `available: yes`, `state: stopped`,
    `ip: 100.127.212.52`
  - 3 network tests pass, including CLI status parsing and state mapping.

## 2026-11-05 (SFTP transfer queue)

- Added chunked SFTP upload/download with per-transfer progress in `scampi-ssh`.
  Transfers update atomic byte counters and check an atomic cancel flag between
  64 KiB chunks; cancelled partial files are removed.
- Added `SftpFactory`, which opens additional SFTP subsystem channels on demand.
  Browsing stays on its existing channel, while transfer workers use separate
  channels, giving real serial or two-way parallel transfers.
- Added the C ABI transfer handle (`new/start/status/wait/cancel/free`) and Qt
  wrappers.
- Reworked the SFTP browser into a queue:
  - per-item rows with direction, filename, progress bar, and status;
  - serial / parallel (2) policy combo;
  - cancel selected or cancel all;
  - queue count and active count;
  - refresh panes only when the queue drains.
- Verification:
  - `cargo clippy --workspace --all-targets -- -D warnings`
  - `cargo test --workspace --all-targets` — 23 passing (new progress state test)
  - `cmake --build build -j2`
  - `--smoke-test`, `--terminal-smoke-test`
- Live SFTP transfer/progress/cancel still needs a real remote host.

## 2026-11-04 (terminal drag-and-drop)

- Added drag-and-drop on `TerminalWidget`, following Remmona's interface:
  DragEnter/DragMove accept only `image/png`, clipboard images, URLs, or text;
  the drop action is forced to `CopyAction` so file managers never move local files.
- Drop priority matches paste: image/files upload to the remote paste directory,
  then remote paths are pasted; plain text is pasted directly; unsupported formats
  produce an error toast.
- Unlike Remmona's webview shim there is no Chromium navigation risk, so the
  native Qt widget handles the events directly.
- Verified: `cargo clippy --workspace --all-targets -- -D warnings`,
  `cargo test --workspace --all-targets` (22 passing), `cmake --build build -j2`.

## 2026-11-04 (clipboard paste upload)

- Added clipboard image/file uploads to the remote `~/.cache/scampi/paste`.
  Images use `image/png` directly when available, otherwise are re-encoded to PNG;
  local file URLs are uploaded from their original path.
- Semantics match Remmona: image > local files > text. Plain `Ctrl+V` still sends
  `^V` for text, while `Ctrl+Shift+V` and the context menu paste text or upload
  image/files. `Ctrl+V` with an image/file uploads it instead.
- Limits: 32 MiB per item, 10 files per paste, sanitized basenames
  (`[A-Za-z0-9._-]`, no leading `.`/`-`/`_`, 80 chars preserving extension),
  `img-YYYYMMDD-HHMMSS-xxxx.png` for images and
  `YYYYMMDD-HHMMSS-<name>` for files.
- The remote SFTP worker creates the paste directory (0700 for `scampi/paste`,
  never chmodding `$HOME` or `/home`), writes files 0600, and prunes regular files
  older than seven days after each upload.
- Uploaded paths are shell-quoted and pasted into the terminal with a trailing space.
  Toasts report upload start, success, and failure.
- Verified: `cargo clippy --workspace --all-targets -- -D warnings`,
  `cargo test --workspace --all-targets` (22 passing), `cmake --build build -j2`.
- Live SFTP upload still needs a real remote host.

## 2026-11-04 (terminal info and stats bars)

- Added `ExecClient` to `scampi-ssh`: one-off commands run on a separate SSH
  channel and no longer contend with terminal reads/writes.
- Added `scampi_ssh_exec` to the C ABI and `sshExec` to the Qt bridge.
- Added `TerminalTab`, wrapping `TerminalWidget` with a remote-info bar and a
  stats bar. Info: OS, sessions, shell. Stats: CPU, RAM, disk, uptime, and
  RX/TX network rates with sparklines.
- Stats are sampled once per second from `/proc`, `df`, `who`, and
  `/etc/os-release`; sampling skips overlapping requests and stops on disconnect.
  Non-Linux remotes keep the `uname` info line and hide unavailable stats.
- The stats command was validated locally against this workstation's `/proc`:
  `os=Arch Linux`, `ram=33`, `disk=41`, plus CPU and network counters.
- Verified: `cargo clippy --workspace --all-targets -- -D warnings`,
  `cargo test --workspace --all-targets` (22 passing), `cmake --build build -j2`.
- Live SSH rendering still needs a real remote host.

## 2026-11-04 (daily-use parity, first batch)

- Added the managed SSH key dialog: ed25519/RSA/ECDSA generation, private-key import,
  public-key export, deletion, SHA256 + MD5 fingerprints, and keyring passphrase storage.
  The managed-key manifest lives in `managed_keys` in `config.toml`.
- Added SSH agent authentication through `SSH_AUTH_SOCK`, keyboard-interactive auth
  (also tried automatically when password auth is rejected), and a jump-host selector
  with the jump connection's own keyring credentials.
- Added JSON import/export for connections, groups, and tags, with duplicate skipping
  and group-name/id remapping. The UI writes/reads the file; serialization stays in Rust.
- Added keepalive, legacy algorithm, and legacy `remmona-{id}` tmux settings.
  Password-authenticated sessions now prompt on startup restore instead of being skipped.
- Sidebar group collapse state persists; drag-and-drop moves between groups persist.
- Added open-all-reachable, error-card dismiss, toast notifications (Bitwarden, SFTP,
  network changes), and the `Ctrl+K` command palette.
- Verification:
  - `cargo clippy --workspace --all-targets -- -D warnings`
  - `cargo test --workspace --all-targets` — 22 passing tests (2 new key-manager tests)
  - `cmake --build build -j2`
  - `QT_QPA_PLATFORM=offscreen ./build/apps/desktop/scampi --json-smoke-test`
    → `imported: 1`, `after: 1`
  - `QT_QPA_PLATFORM=offscreen ./build/apps/desktop/scampi --key-smoke-test`
    → `generated: yes`, `listed: 1`, `public: ssh-ed25519`, `deleted: yes`
- Live SSH agent/jump-host/keyboard-interactive checks still require real hosts.

## 2026-11-04 (packaging)

- Release build uses `cargo --release`; GUI and `scampi-cli` are installed.
- Embedded Inter/JetBrains Mono fonts and the Scampi SVG icon.
- Added desktop entry, AppStream metadata, hicolor icon, GPL/OFL licenses.
- Added `packaging/linux` install instructions and `packaging/arch/PKGBUILD`.
- Built `scampi-0.1.0-1-x86_64.pkg.tar.zst` successfully.
- Added `.github/workflows/linux.yml` for build/test and Arch package build.
- Added `.github/workflows/windows.yml` for a Windows MSVC/Qt build.
- Added a Windows build script and icon resource; Windows is not yet verified locally.


## 2026-11-06 (RDP, Bitwarden, network, dashboard)

- RDP backends:
  - Linux still uses `xfreerdp` with a 0600 `/dev/shm` args file.
  - Windows prefers `wfreerdp`/`wfreerdp3`, then falls back to `mstsc`.
  - `mstsc` receives a UTF-16LE/BOM `.rdp` file with a DPAPI `password 51:b:`
    blob; the file is removed after launch.
  - Wayland clipboard bridging uses `wl-paste --watch xclip`, and the RDP tab
    exposes a `wmctrl`/`xdotool` fullscreen toggle.
  - `cargo check -p scampi-rdp --target x86_64-pc-windows-gnu` passes;
    live Windows RDP still needs a real host.
- Bitwarden:
  - Added optional 2FA method/code fields and `bw login --method/--code`.
  - Added auto-sync after connection create/edit/delete using the saved
    `bw_session`.
  - Remote deletion runs before local deletion when a vault session exists.
  - Settings now persist cloud/self-hosted mode, server URL, and email.
  - Pull-before-push sync with timestamp revision checks reports conflicts
    instead of silently overwriting newer local edits.
- Reachability/network:
  - Linux `ip monitor link route address` triggers immediate network refresh
    and reachability checks; the 10s poll remains as fallback.
  - Dashboard shows an indeterminate checking bar while checks are pending.
  - LAN/VPN are chips; Tailscale remains a clickable chip.
  - Tailscale `down` runs on exit with an 8s timeout.
  - Added Windows PowerShell and macOS `route`/`ifconfig` network fallbacks.
- Dashboard:
  - Restored Remmona card chrome: mantle background, hover/border states,
    SVG avatars with online dot, star icon, tmux badge, group footer.
  - Added the `Nuova connessione` / `Scorciatoie` action row and app footer.
  - Pinned/online cards sort by name; sections dedup session > pinned > online;
    DA CONTROLLARE remains a separate error section with timestamps.
  - Session durations update in place every second instead of rebuilding cards.
- Verification:
  - `cargo clippy --workspace --all-targets -- -D warnings`
  - `cargo test --workspace --all-targets`
  - `cmake --build build-release -j2`
  - Offscreen smoke tests with empty and migrated populated DBs
  - Windows RDP crate cross-check; no live Windows/xfreerdp/Bitwarden host.

## 2026-11-10 (reachability fingerprints, Remmona import audit)

- Reachability: SSH badges stayed grey forever because the Remmona
  `fingerprint_captured` step was never ported; `host_fingerprint` was only
  ever set by the legacy import. The verified host key of a connected session
  is now stored (`scampi_ssh_record_host_fingerprint`), so the next check turns
  green and the connection appears under RAGGIUNGIBILI.
- Badges: green = reachable and verified (SSH key matches; RDP port open),
  orange = reachable SSH without a saved key (`unverified`, counts as online),
  purple = key mismatch, red = unreachable, none = not checked yet.
- Remmona import fixes: Windows legacy dirs use `%LOCALAPPDATA%`; Windows reads
  Python keyring's `account@remmona` / `remmona` layout; nothing is written
  into legacy dirs (copies go next to `scampi.db`/`config.toml`); a non-empty
  `scampi.db` is backed up before re-import; bad legacy DBs are rejected before
  any write; `auth_type` wins over a stale `key_path`; `list --db` is
  read-only; pre-2026 lowercase dirs; Qt INI escapes; `last_error_at` in local
  time like Remmona.
- Still open: Windows registry QSettings are not read (documented);
  `last_connected_at` is imported but never updated or shown.

## 2026-11-10 (Remmona UI parity)

- Terminal keeps Tab/Shift+Tab for the remote shell (`focusNextPrevChild`
  returns false; unforwarded Tabs are swallowed); UI test fails without it.
- SSH info/stats bars ported from Remmona `terminal_bars.py`: order info bar,
  stats bar, terminal; CPU from load/nproc, RAM used/total GB, DSK, NET delta,
  UP; 1 s polling; CPU/NET sparklines (60 samples); OS once, users every 30 s.
- Sidebar header/toolbar styled inline like Remmona (segmented SSH/RDP, Online,
  open-all, add, search); minimum width max(180, rows' needs).
- Top-bar Tailscale control is a rounded pill (22 px, radius 11) with Remmona's
  state colors/tooltips and a fixed width from its label, so theme switches no
  longer clip it; dashboard network chips are single-line, fixed-size, Remmona
  texts; dashboard restyles on theme switch.
- Toasts ported from Remmona `widgets/toast.py` (`Toast`, `ToastKind`): child of
  the main window placed above the real status bar height, fixed size (one line
  ≤ 420 px, else two), accent dot info/success/error, fade, click to dismiss.

## 2026-11-11 (terminal scrollback)

- Wheel scroll fixed: `SshSession::scroll` routes to tmux copy-mode only after a
  connect-time `tmux -V` probe (≥ 2.4); without tmux it falls back to local
  scrollback instead of swallowing the wheel.
- `TerminalSession::scroll` follows tmux's sign (negative = into history); before,
  wheel-up and selection auto-scroll moved the local viewport the wrong way.
- Zero vertical wheel deltas are ignored; key presses snap the viewport back to
  the live screen.
- tmux copy-mode never engaged: the generated command started with `s=$((`,
  which shells parse as arithmetic expansion, so it aborted before reaching
  tmux. Now `s=$( (…) )`; reproduced and verified against a local sshd with
  tmux 3.8 (`pane_in_mode=1`, `scroll_position=5` after one wheel step).

## 2026-11-10 (crash on prompt cancel)

- Dashboard cards/chips and sidebar double-click now defer activation to a 0 ms
  timer. The passphrase prompt runs a nested event loop; the reachability
  poller called `DashboardWidget::rebuild()` during it, which hides and
  `deleteLater`s every card. When the prompt closed, `QApplication::notify`
  resumed dispatching the mouse release to the freed card and crashed in
  `QWidget::setAttribute` — reproduced by the user on cancel/Esc.
- `DashboardWidget::setReachability` now returns early when the online,
  unverified and mismatch sets are unchanged (it runs once per second).
- Regression test `dashboardClickSurvivesRebuild`: click a card, force a rebuild
  that destroys it, and verify the deferred activation still fires.

## 2026-11-12 (SFTP drag and drop)

- The local and remote panes accept drops from each other: local → remote
  uploads, remote → local downloads. Blank-area drops target the pane's current
  directory; dropping on a folder row targets that folder.
- Drag payloads use an app-private MIME type carrying path/dir/symlink flags,
  so remote paths never get mistaken for local files. Local drags also expose
  `text/uri-list` for dragging files out to the desktop.
- Same-pane drops and non-SFTP payloads are rejected; multi-selection drags are
  supported. Rows use one extra font point and 7 px vertical padding (32 px
  tall), with alternating row backgrounds, hover highlighting, and a blue
  selected-row background across all columns.
- Verified with a throwaway Qt harness (payload round-trip, cross-pane drops,
  folder targeting, same-pane/malformed rejection, rendered row colors) plus
  `UiTests::sftpBrowserSupportsDragAndDrop`; 21/21 UI tests pass.
- Left for later: dragging from the OS directly onto a remote pane, dragging
  remote entries out to the OS, move semantics, and a drop-target highlight on
  folder rows. The current implementation transfers copies between the panes.

## 2026-11-18 (SFTP without a terminal tab)

- `MainWindow::openSftp` no longer requires a connected terminal: it reuses a
  connected terminal or SFTP-only session when there is one, otherwise it
  collects the same credentials as a terminal connection (password, jump host,
  stored key passphrase) and starts a hidden `TerminalTab` as the session
  owner. The SFTP browser tab appears when the session reports connected.
- The hidden session is kept in `m_sftpOnlySessions` keyed by the SSH handle
  (pending ones in `m_sftpConnecting` by connection id), so a passphrase retry
  replaces the handle instead of leaving a stale entry.
- Closing the last SFTP browser for that session closes it; `closeTab`,
  `closeTabsForConnection` (connection deletion) and `activeSessionCount`
  handle the hidden sessions. RDP connections are rejected with a toast.
- Opening a terminal for a connection with a connected SFTP-only session
  promotes the existing hidden `TerminalTab` into a tab (the SSH session
  already owns a shell): no second authentication, SFTP browsers stay attached,
  palette and terminal options are refreshed on promotion. A session that is
  still connecting is not promoted — a new terminal connection is made.
- Fixed: closing a terminal tab destroyed the SSH session its SFTP browser
  used. `closeTab` now demotes a connected terminal with attached SFTP
  browsers back into a hidden SFTP-only session (same session, no
  reconnection); Ctrl+D still disconnects everything. Reopening the terminal
  promotes the same session again.
- Verified through build + existing UI tests; the live connect path needs a
  real SSH server and a window, so it remains manual.

## 2026-11-19 (SFTP browser fixes)

- Fixed: downloads never worked. `startNextTransfers` passed the job's
  source/destination straight into `startSftpTransfer(local, remote)`, so a
  download asked the server for the local path. `SftpTransferJob` now stores
  `local`/`remote` explicitly and `enqueueTransfer(upload, local, remote)` is
  direction-agnostic.
- Folder downloads create the local directory (empty folders included).
- Remote listings run `realpath` before `read_dir`: `SftpClient::list` returns
  `SftpListing { path, entries }`, the browser shows the absolute directory
  (`.` → remote home) and entry paths are absolute. Entries are sorted
  directories first, then by name ignoring case, matching the local pane.
- Both panes track the last loaded directory (`m_localDirectory`,
  `m_remoteDirectory`), so unsubmitted path edits never redirect transfers; a
  failed load restores the field. Relative remote paths typed in the field
  resolve against the current directory.
- Added a parent-directory (↰) button to each pane; disabled at `/`.
- Transfer table gained «Inizio»/«Fine» columns after «Stato» (HH:mm:ss,
  full date in the tooltip); cancelled queued jobs get an end time only.
- Drags show a compact chip instead of the rendered rows: the name column
  (icon + name) for one item, «📁 N cartelle · 📄 M file» for several.
- `sftpList(..., &error)` now reports bridge errors through `error` instead of
  throwing, which the UI-thread callers (`downloadDirectoryRecursive`,
  `ensureRemoteDirectory`) relied on.
- Verified with the fake-server listing test (canonical path, order, absolute
  entry paths), `UiTests::sftpBrowserSupportsDragAndDrop` (parent button),
  `just test`, and `just lint`. Live transfers need a real server: manual.

## 2026-11-19 (SFTP browser operations and terminal-at-path)

- Cause of «Rinomina/Permessi do nothing» (user saw no dialog): the toolbar
  buttons acted on the remote tree's `currentItem()` only, so with a local
  selection they returned silently. Every operation now acts on an explicit
  pane (`SftpPane`) — the focused one for keys, the clicked one for the menu —
  and reports a status message when the selection doesn't fit.
- Both panes support every operation. Local delete uses `QFile::moveToTrash`;
  remote delete is permanent. Both ask for confirmation.
- Keys (`SftpTreeWidget::keyPressEvent`): Enter opens (exactly one folder is
  entered; otherwise every selected file opens in its default program, remote
  ones after downloading into `<cache>/sftp-open/<hash(session, path)>/`,
  pruned after 7 days); F2 renames exactly one item; Delete deletes the
  selection. Double-click does the same as Enter.
- Right-click selects the clicked item (keeping an existing multi-selection
  that contains it) and opens a menu with open, upload/download, «Nuovo»,
  rename, permissions, delete, open in terminal, refresh. «Nuovo» targets the
  clicked folder, or the current folder for a file/empty space; the path-bar
  «+ Nuovo» button uses a single selected folder the same way.
- Remote «Nuovo» adds empty file (`SftpRequest::CreateFile`,
  CREATE|EXCLUDE) and symlink (`SftpRequest::Symlink`, arguments sent in
  OpenSSH's reversed order). Permissions are prefilled from the first selected
  item and apply to the whole selection.
- Search: per-pane filter row toggled by the 🔍 button; its dropdown
  «Ricerca speculare» mirrors the text into the other pane. Hidden rows are
  deselected so keys never act on invisible entries. Escape closes it.
- The pane without focus is dimmed with a `QGraphicsOpacityEffect` (0.55).
- Toolbar trimmed to Carica/Scarica + symlink/transfer policy; refresh, new,
  search and terminal buttons sit next to each path.
- «Apri nel terminale» on the remote pane: `SshSession::open_shell` opens a new
  PTY channel on the authenticated connection running
  `cd -- '<dir>' 2>/dev/null; exec "${SHELL:-/bin/sh}" -l` (nothing typed, so
  nothing in shell history), exposed as `scampi_ssh_open_shell` →
  `sshOpenShell` → `TerminalTab::startShell`. Child shells forward
  exec/SFTP/tunnel commands to the parent worker; closing one closes only its
  channel. MainWindow keeps the parent alive (hidden owner) while child
  terminals or SFTP browsers use it; Ctrl+D on the parent ends the children.
  Local pane: `$TERMINAL`, then common emulators with their working-dir flag.
- Verified: fake-server tests for child shells (quoted `cd`, echo isolation,
  parent freed first, tunnels through a child) and SFTP wire arguments
  (create-file flags, symlink order, rename, setstat); new
  `UiTests::sftpBrowserPanesFilterAndKeyboard` (focus dimming, filter,
  mirror, Escape, Enter into a folder); `just test`, `just lint`. Real-server
  behaviour (child shells, opening files, terminal emulators) is manual.
- Follow-up: the path-bar buttons were text glyphs (`↰`, `⟳`, `🔍`, `>_`) that
  rendered inconsistently (⟳ fell back to «0»). They are now 32 px icon-only
  `QToolButton`s using the themed Lucide SVGs (new: `corner-left-up`,
  `file-plus`, `link`, `lock`, `external-link`), styled like the
  app's buttons; Carica/Scarica, the «Nuovo» menu and the context menu got
  icons too. `SftpBrowserWidget::applyPalette` re-tints them; MainWindow calls
  it on creation and on theme change. Checked with an offscreen render.
- «Ricerca speculare» showed no check mark: a checkable `QAction` with an icon
  draws the icon in the indicator slot. The action has no icon now, so the
  check is visible. The choice is saved as `sftp_mirror_search` in
  `settings.toml` (`Settings`, `SettingsPatch`, `SettingsRecord`): MainWindow
  applies it to new browsers (`setMirrorSearch`, no signal) and on the user's
  toggle (`mirrorSearchChanged`, emitted from `triggered`) saves it and syncs
  every open browser.

## 2026-11-24 (tmux toggle)

- `ssh_tmux` (default `true`, so older `settings.toml` files keep tmux) is in
  `Settings`, `SettingsPatch` and `SettingsRecord`; View > «Usa tmux per le
  sessioni SSH» toggles it.
- The SSH connect JSON carries `tmux` (missing = true); the bridge only sets
  `with_tmux_session` when it is true.
- The choice is fixed per tab: `TerminalWidget::setTmuxRequested` before
  `start()`, reused on reconnect. `MainWindow::openConnection` takes an
  optional override, sent by the sidebar entry «Apri senza tmux» / «Apri con
  tmux» (SSH only, label follows the setting). A hidden SFTP-only session is
  promoted only when it was started with the same choice.
- Restored sessions, the dashboard and «Apri tutte le raggiungibili» use the
  setting.
