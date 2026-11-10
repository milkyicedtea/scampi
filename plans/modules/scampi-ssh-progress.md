# Scampi SSH / terminal session — progress

## 2026-11-04

- `alacritty_terminal` is the native emulation core; xterm.js is not used.
- Added `crates/scampi-terminal` and a C ABI frame buffer.
- Added `crates/scampi-ssh` using `russh 0.63` on a dedicated Tokio runtime thread.
- Added the Qt `TerminalWidget`: cell painting, cursor, wheel scroll, basic key encoding.
- Clicking/double-clicking a connection opens an SSH tab; password/key auth is prompted.

Verified:

```text
cargo test --workspace --all-targets   11 passed
cargo clippy --workspace --all-targets -- -D warnings   clean
QT_QPA_PLATFORM=offscreen ./build/apps/desktop/scampi --terminal-smoke-test
  terminal cells: 80
  first: h
QT_QPA_PLATFORM=offscreen ./build/apps/desktop/scampi --smoke-test --db ...
  connections: 1
```

Current limits:

- Changed host keys are blocked; unknown keys can be accepted and saved to `known_hosts`.
- Password and private-key auth work; SSH agent is not implemented.
- Passwords and key passphrases are stored in the OS keyring, with legacy `remmona` service fallback.
- No selection/copy, mouse reporting, bracketed paste, or tmux persistence yet.
- Terminal palette is Mocha at creation; light-theme terminal palette is pending.
- SSH session close is best-effort; the UI destroys the handle and the runtime thread exits.

## 2026-11-05 (SFTP transfers)

- Added chunked 64 KiB upload/download transfers with atomic byte counters and
  cancellation, plus partial-file cleanup on cancel/error.
- Added `SftpFactory` so extra SFTP subsystem channels can be opened on demand.
  This keeps directory browsing independent from transfer workers and allows the
  UI to choose serial or two-way parallel transfers.
- Added transfer handles to the bridge (`new`, `start`, `status`, `wait`,
  `cancel`, `free`) with a 30-minute wait ceiling.
- Verification: 23 Rust tests, clippy clean, CMake build and smoke tests pass.
- Live transfer/progress/cancel verification still needs a real SSH/SFTP host.

## 2026-11-04 (auth, jump hosts, keys)

- Added SSH agent authentication through `SSH_AUTH_SOCK` (`AgentClient` +
  `authenticate_publickey_with`) and keyboard-interactive authentication. Password
  auth now falls back to keyboard-interactive with the same secret.
- Added jump-host connections over a `direct-tcpip` channel; the target SSH
  session runs over `client::connect_stream`, and the jump handle is kept alive.
- Added keepalive and legacy algorithm preferences (group14/group1 SHA-1,
  CBC ciphers, SHA-1 MACs).
- Added legacy `remmona-{id}` tmux attach/scroll handling alongside `scampi-{id}`.
- Added managed SSH key utilities: generate/import/export/delete and SHA256/MD5
  fingerprints, with passphrase validation on import.
- Password-auth restore now prompts instead of silently skipping sessions.
- New tests: encrypted key import requires the passphrase; generated key can be
  inspected, exported, and deleted. Workspace total: 22 passing tests.
- Live agent/jump-host/keyboard-interactive verification still requires real hosts.
