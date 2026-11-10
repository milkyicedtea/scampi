# Scampi — remaining work

Status snapshot: the core SSH path, native terminal, SFTP, tunnels, Linux RDP,
Bitwarden CLI sync, reachability/network dashboard, Linux install, and Arch
package are implemented.

Verified at the time of writing:

- `cargo clippy --workspace --all-targets -- -D warnings`
- `cargo test --workspace --all-targets` — 137 passing tests, 2 opt-in live tests ignored
- `ctest --test-dir build-release` — 9 Qt UI behavior cases passing offscreen
- `docs/en` and `docs/it` architecture, user, migration, and integration guides
- opt-in live SSH/SFTP and Bitwarden/Vaultwarden tests ready for real endpoints
- `cmake -DCMAKE_BUILD_TYPE=Release` build + staged `/usr` install
- Arch package `scampi-0.1.0-10-x86_64.pkg.tar.zst`
- Extracted package smoke test, `scampi-cli migrate/list`, `desktop-file-validate`

The items below are the remaining differences from the Python Remmona project
and known production gaps. The Remmona reference source is most likely at
`../Remmona` — use its `tests/` and `ARCHITECTURE.md` when checking parity.

## P0 — daily-use parity

### Connections and sidebar

- [x] Import/export JSON UI (the CLI/import path exists, the dialogs do not).
- [x] Jump-host selector in the connection dialog and per-host credentials.
- [x] Open-all-reachable action.
- [x] Persist sidebar drag-and-drop group moves.
- [x] Persist group collapse state.
- [x] Error-card dismiss action on the dashboard.
- [x] Command palette (`Ctrl+K`) with search/connect.
- [x] Toast notifications for sync/upload/network events.
- [x] Custom tab labels with active-session dot and close button hover state.

### Menus, shortcuts, and status bar

- [x] Restore the Remmona connection-menu actions and shortcuts: Connect
      (`Ctrl+Return`), Disconnect (`Ctrl+D`), Open SFTP browser (`Ctrl+F`), and
      toggle sidebar (`Ctrl+B`).
- [x] Restore themed menu icons. All 26 Remmona SVGs are bundled and menu
      actions use themed icons.
- [x] Status-bar parity: active SSH/RDP session counts (`N SSH · M RDP`) and the
      light/dark theme toggle button.
- [x] Tailscale menubar corner control with periodic refresh, in addition to the
      dashboard chip.

### Migration completeness

- [ ] Import Windows Remmona QSettings registry values, not only
      `Remmona.conf`. Remmona uses native `QSettings("Remmona","Remmona")`,
      which is registry-backed on Windows; today those preferences require
      manual re-entry.
- [x] Optionally import Remmona's `last_session.json` so SSH tabs restore across
      migration. Existing Scampi session files are kept.

### SSH and terminal

- [x] SSH agent authentication.
- [x] Keyboard-interactive authentication.
- [x] Keepalive/algorithm compatibility settings.
- [x] Restore password-auth sessions when the keyring has no saved password,
      instead of silently skipping them.
- [x] Option to attach to legacy `remmona-{id}` tmux sessions as well as
      `scampi-{id}`.
- [x] Terminal info bar: remote OS, users, shell.
- [x] Terminal stats bar: CPU, RAM, disk, uptime, network sparklines.
- [x] Clipboard image/file paste upload to `~/.cache/scampi/paste`.
- [x] Local file drag-and-drop onto the terminal.
- [x] Scrollback selection beyond the visible viewport.
- [x] Terminal Latte palette when the app is in light mode.
- [x] Cursor shapes/blink, bold/italic/underline rendering, IME edge cases.
- [x] Damage tracking and glyph cache for large terminal sizes.

### SFTP and tunnels

- [x] Transfer queue with progress, cancel, and serial/parallel policy.
- [x] Directory upload/download UI.
- [x] Symlink policy and permission editing.
- [x] Tunnel copy-port action.
- [x] Tunnel byte counters.
- [x] Clean up already-established relay connections when a tunnel is stopped.
- [x] Optional tunnel persistence across app restarts (currently in-memory).

### Key manager

- [x] Generate ed25519/RSA/ECDSA keys.
- [x] Import private keys.
- [x] Export public keys.
- [x] Delete managed keys.
- [x] Display fingerprints (compatible with existing MD5 values; SHA256 preferred).
- [x] Passphrase handling for generated/imported keys.

## P1 — feature-surface parity

### RDP

- [x] Windows `mstsc` backend.
- [x] Windows DPAPI password handling.
- [x] Windows `wfreerdp` support if preferred.
- [x] Clipboard bridge and fullscreen toggle.
- [ ] Verify Linux `xfreerdp` against a real host.
- [ ] Optional IronRDP backend for an embedded future.

### Bitwarden

- [x] Two-factor login flow through `bw`.
- [x] Auto-sync after connection create/edit/delete.
- [x] Deletion propagation.
- [x] Conflict handling/revision checks.
- [x] Persist server URL, email, and cloud/self-hosted mode.
- [ ] Optional E2E client fallback if the CLI is unacceptable.
- [ ] Real-vault integration test.

### Reachability and network

- [x] Netlink-triggered immediate reachability checks (`ip monitor`).
- [x] Online-check spinner/progressive reveal.
- [x] Tailscale status and manual `up`/`down` toggle.
- [x] Auto-down on exit.
- [x] Network chips rather than the current text strip.
- [x] Cross-platform network-info fallbacks beyond Linux.

### Dashboard

- [x] Exact card/section parity with Remmona.
- [x] Session duration refresh without rebuilding all cards.
- [x] Error timestamp display and dismiss.
- [x] Pinned/online/session dedup edge cases.

## P2 — Windows and distribution

- [ ] Verify the Windows build on a real MSVC/Qt machine.
- [ ] MSI/NSIS installer.
- [ ] Start-menu and desktop shortcuts.
- [ ] AppUserModelID `Scampi.Scampi`.
- [ ] Add/Remove Programs entry and uninstaller.
- [ ] Windows CI validation (the workflow exists but is unverified).
- [ ] AppStream URL warning fix once the public repository exists.
- [ ] AUR/distro repository publication.
- [ ] Release signing/checksums.
- [ ] Optional auto-update mechanism (not present in Remmona either).

## P3 — testing and documentation

### 297-case Remmona behavior suite

Baseline: the original suite is at `../Remmona/tests`. It collects and passes
**297 cases** — 200 test functions expanded by parametrization. It is a behavior
suite, not a literal source-port target: many tests mock Python internals
(`paramiko`, `keyring`, PySide `QSettings`) or inspect PyInstaller/Windows
artifacts. Port the behavior and invariants; rewrite or intentionally drop the
architecture-specific cases.

| Suite | Cases | Port mode | Blocker / Scampi equivalent |
|---|---:|---|---|
| `test_rdp_manager.py` | 55 | Mostly direct | Expose validation and safe-log-name helpers without spawning a client |
| `test_bitwarden_client.py` | 40 | Rewrite | Python E2E crypto/HTTP client is replaced by the `bw` CLI |
| `test_paste_upload.py` | 33 | Port after helpers | Naming/sanitization is split across C++/Rust; path is `scampi` not `remmona` |
| `test_database.py` | 29 | Port after storage gaps | Missing search, tag CRUD, group color, replace-import semantics |
| `test_netinfo.py` | 28 | Mostly port | Parsers are public; command execution needs injection |
| `test_tmux_scroll.py` | 27 | Port after implementation | Missing scroll pump, mouse-mode tracker, version check, wheel encoding |
| `test_tailscale.py` | 23 | Partial rewrite | Parse tests are portable; escalation is operator-based, not sudo/pkexec |
| `test_windows_packaging.py` | 11 | Rewrite | Targets Python scripts/PyInstaller; Scampi packaging is different |
| `test_formatting.py` | 11 | Move or adapt | `formatDuration` currently lives in C++ |
| `test_credentials.py` | 9 | Port after seam | `CredentialManager` has no injectable keyring backend |
| `test_reachability.py` | 8 | Port after extraction | Fingerprint classification is private and uses real network |
| `test_ssh_manager.py` | 7 | Rewrite/adapt | Original mocks paramiko internals; `russh` has no transport trait |
| `test_models.py` | 7 | Adapt | Original `to_dict()["tags"]`; Scampi exposes tags separately |
| `test_settings.py` | 5 | Rewrite | Original tests QSettings `sync_token`; Scampi uses the `bw` CLI session |
| `test_sftp_manager.py` | 4 | Port after fix | Add dangerous-name filtering to SFTP listings first |

Suggested split: roughly 240 cases are behavior-portable with new test seams;
about 56 are Python/architecture-specific and need rewritten equivalents.

### Prerequisites before mass porting

- [x] Storage feature gaps: connection search, tag create/get-or-create/
      add/remove/delete, group color, true export/import replacement, and tags
      in connection serialization.
- [x] Test seams: injectable credential backend; command runner for
      network/Tailscale/RDP; fake SSH/SFTP transport or local test server.
- [x] Public pure helpers: RDP validation/safe log name, paste remote-name and
      basename logic, SFTP path filtering, tmux scroll command/pump/tracker/
      wheel encoding, shared duration formatting.
- [x] Decide deliberate replacements: `bw` CLI tests instead of E2E crypto;
      TOML settings tests instead of QSettings `sync_token`; Rust packaging
      tests instead of Python script tests; `remmona` -> `scampi` path changes.
- [ ] Keep a mapping table from original test ID to Scampi test ID and
      `ported` / `rewritten` / `not applicable` status while porting.

### Port order

- [x] Phase A — storage, model serialization, formatting.
- [x] Phase B — pure helpers: RDP, netinfo, paste, SFTP filtering, tmux.
  - [x] RDP validation, safe log name, exit classification, log-tail tests.
  - [x] Netinfo parser/build/VPN tests.
  - [x] SFTP listing filtering tests.
  - [x] Paste basename/remote-name helpers and tests.
  - [x] Tmux command/tracker/pump/wheel helpers and tests.
- [x] Phase C — credentials, settings, command-runner seams.
  - [x] Credential backend trait + in-memory/unavailable backends + 9 parity tests.
  - [x] Settings/TOML replacements for QSettings `sync_token` tests.
  - [x] Command-runner seams for netinfo and Tailscale; RDP remains pure-function tested.
- [x] Phase D — SSH, SFTP, reachability, tunnels against fake transport.
  - [x] SSH fake server: password auth, disconnect, unknown/changed host keys.
  - [x] SFTP fake subsystem: path-filtered listings.
  - [x] Reachability fingerprint classification.
  - [x] Tunnel echo, live byte counters, stop/cleanup.
- [x] Phase E — Bitwarden, Tailscale, Windows packaging rewrites.
  - [x] Bitwarden pull sanitization, payload shape, 2FA detection, conflict timestamps.
  - [x] Tailscale status/IPv4 parsing and operator-escalation hints.
  - [x] Windows icon, build-script, resource, and CMake-install tests.
- [x] Phase F — C++/UI tests for dialogs, sidebar, dashboard, terminal.
  - [x] Qt Test target running with `QT_QPA_PLATFORM=offscreen`.
  - [x] Connection and Bitwarden dialog state.
  - [x] Sidebar grouping, search, protocol/online filters, collapse, selection.
  - [x] Dashboard card dedup, sections, error dismissal, network/Tailscale actions.
  - [x] Terminal and terminal-tab initial disconnected state.
- [ ] Phase G — live SSH/RDP/Bitwarden/Vaultwarden integration tests.
  - [x] Opt-in live SSH/SFTP test (ignored by default).
  - [x] Opt-in read-only Bitwarden/Vaultwarden live test.
  - [x] RDP and Vaultwarden manual smoke checklists.
  - [x] Linux/macOS Bash and Windows PowerShell runner scripts with a default `live-test.env` template.
  - [ ] Run against real endpoints and record results.
- [x] Phase H — English/Italian architecture and user documentation.
  - [x] `docs/en/architecture.md`, `user-guide.md`, `migration-remmona.md`, `integration-testing.md`.
  - [x] `docs/it/architettura.md`, `guida-utente.md`, `migrazione-remmona.md`, `test-integrazione.md`.
- [x] Phase I — migration guide from Remmona (`scampi-cli migrate`).
  - [x] Documented defaults, flags, backups, keyring fallback, verification, rollback.
  - [x] Documented the Windows registry-QSettings limitation explicitly.

Do not port tests before their prerequisite behavior exists: failures would
describe missing Scampi features, not regressions.

## Intentional differences (not TODO unless requirements change)

- **Terminal engine:** `alacritty_terminal` replaces xterm.js. This is the chosen
  native path, not a regression.
- **Bitwarden:** the official `bw` CLI replaces the Python E2E client. It requires
  `bw`, supports 2FA/auto-sync, and still needs live-vault validation.
- **RDP:** external FreeRDP on Linux and `wfreerdp`/`mstsc` on Windows. IronRDP
  remains an optional future backend, not an intentional omission.
- **Tags/nested groups:** these existed in the Remmona schema but had no UI;
  Scampi keeps the schema and also exposes no UI for them.
- **Python build/dev wrappers:** `install.sh`, `run.sh`, `run.bat`,
  `build_windows.py`, and `tools/make_ico.py` are replaced by CMake/Arch
  packaging and static icon assets. They are not feature-port targets.

## Suggested order

Kept as a checklist so completed work remains visible. The detailed test-parity
sequence is under P3.

- [x] Key manager, SSH agent, jump host, import/export UI.
- [x] Terminal info/stats bars, paste upload, drag-and-drop.
- [x] SFTP transfer queue, tunnel polish.
- [ ] Windows RDP + installer. — RDP done; installer remains in P2.
- [x] Bitwarden 2FA/auto-sync, Tailscale/netlink.
- [ ] Test parity and documentation. — in progress; see P3.

## Definition of daily-driver done

- [ ] Existing Remmona DB/settings/keyring migrate without manual repair.
- [ ] SSH agent, password and key auth all work.
- [ ] Jump hosts and known_hosts behave correctly.
- [ ] Key manager covers generate/import/export/delete.
- [ ] Terminal copy/paste/selection/mouse/tmux are reliable.
- [ ] SFTP transfers have progress and cancellation.
- [ ] Tunnels can be created, inspected, and stopped cleanly.
- [ ] RDP works on Linux and Windows.
- [ ] Bitwarden sync is automatic and handles 2FA.
- [ ] Linux and Windows packages install and uninstall cleanly.
