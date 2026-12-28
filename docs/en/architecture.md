# Architecture

Scampi keeps the mature Qt Widgets shell from Remmona and moves protocol,
storage, credential, and process work into Rust. The C++ layer is a presentation
and orchestration shell; it does not implement SSH, SFTP, SQLite, keyring,
Bitwarden, or terminal emulation.

## Process model

```mermaid
flowchart LR
    UI["Qt Widgets C++ shell\napps/desktop"]
    ABI["C ABI\ncrates/scampi-bridge"]
    CORE["Rust crates\nstorage, ssh, terminal, rdp,\nbitwarden, network, credentials"]
    DB[("scampi.db\nSQLite")]
    KEY[("OS keyring")]
    EXT["External tools\nbw, tailscale, xfreerdp,\nwfreerdp/mstsc, tmux"]

    UI -->|"JSON strings"| ABI
    ABI --> CORE
    CORE --> DB
    CORE --> KEY
    CORE --> EXT
```

`scampi-bridge` exposes `extern "C"` functions. JSON-returning functions allocate
a string that C++ releases with `scampi_string_free`. The Qt side calls these
functions from `apps/desktop/rust_bridge.cpp` and keeps widget state in C++.

Long-lived Rust work runs outside the UI thread:

- SSH sessions own a worker thread and a tokio runtime.
- SFTP uses a separate subsystem channel on the same authenticated SSH session.
- Terminal frames are polled by the UI timer.
- RDP, Tailscale, and Bitwarden run external commands and report results back.

## Crates

| Crate | Responsibility |
|---|---|
| `scampi-core` | XDG/`APPDATA` paths, permissions, TOML settings, legacy QSettings INI migration |
| `scampi-storage` | SQLite schema, CRUD, export/import, legacy Remmona DB import, review marks |
| `scampi-xpipe` | Read-only XPipe vault import: decryption, SSH/RDP mapping, RDP client detection |
| `scampi-credentials` | Keyring abstraction, `scampi` service, `remmona` fallback |
| `scampi-ssh` | russh login, host keys, exec, SFTP, tunnels, key generation/import/export |
| `scampi-terminal` | `alacritty_terminal` screen model, PTY input, OSC 52 copies and query replies |
| `scampi-rdp` | FreeRDP/mstsc command construction, config validation, log classification |
| `scampi-bitwarden` | `bw` CLI login/session, secure-note payloads, two-way sync |
| `scampi-network` | LAN/VPN netinfo, Tailscale status parsing and commands |
| `scampi-reachability` | TCP reachability, host fingerprint comparison |
| `scampi-bridge` | Stable C ABI for the Qt application |
| `scampi-cli` | `migrate`, `list`, `settings`, and `paths` commands |

## Data locations

### Linux

| Purpose | Path |
|---|---|
| Database | `~/.local/share/scampi/scampi.db` |
| Settings | `~/.config/scampi/config.toml` |
| Logs | `~/.local/share/scampi/logs/` |
| Last session | `~/.config/scampi/last_session.json` |
| Explorer cache | `~/.cache/scampi/` |
| Legacy database | `~/.local/share/Remmona/remmona.db` |
| Legacy QSettings | `~/.config/Remmona/Remmona.conf` |

`XDG_DATA_HOME` and `XDG_CONFIG_HOME` are honoured when absolute. Existing
`Scampi` data and config directories are renamed to lowercase `scampi` on first
start.

### Windows

| Purpose | Path |
|---|---|
| Database, settings, logs | `%APPDATA%\Scampi\` |
| Legacy database/settings | `%APPDATA%\Remmona\` |

`scampi-cli paths` prints the resolved paths for the current process.

Directories are created with user-only permissions where the platform supports
it. The database and settings files are also permission-restricted on Unix.

## Storage

SQLite is the source of truth for connections, groups, tags, and connection-tag
links. The schema is created on first open and missing columns are added with
`ALTER TABLE` so older Scampi databases keep working.

Connections contain SSH and RDP fields in one table. `connection_type` is `ssh`
or `rdp`; RDP-only columns are null for SSH entries. Passwords and passphrases
are not stored in SQLite. They live in the OS keyring, keyed by connection ID and
key path.

`Storage::import_legacy` opens the Python database read-only, writes a
consistent copy of it next to `scampi.db`, backs up a non-empty `scampi.db`, and
replaces the target tables in one transaction. Nothing is written into the
legacy directories. `scampi.db` is a separate file.

## Credentials

The keyring service is `scampi`. The Rust store first reads `scampi`, then falls
back to the Python service `remmona`; a legacy hit is copied forward without
deleting the Python entry. Account names are compatible with Remmona:

- `conn_{connection_id}` for SSH connection passwords
- `key_{key_path_with_slashes_replaced}` for key passphrases
- `secret_sync_token` for the Bitwarden sync token
- `secret_bw_session` for the Bitwarden CLI session

If no keyring backend is available, the application prompts for credentials for
the current session instead of storing them. Secrets are never written to TOML,
SQLite, or logs.

## SSH, SFTP, and tunnels

`SshSession` owns the connection and a worker thread. The UI receives terminal
bytes and sends keystrokes through the bridge. Exec and SFTP requests use
separate SSH channels so they do not block terminal reads.

Host-key policy:

- Unknown keys become pending and are not trusted automatically.
- The user may trust an unknown key; it is appended to `known_hosts`.
- A changed key for a known host is never trusted or overwritten automatically.
- Fingerprints are stored locally for reachability display only; they are not
  written to Bitwarden.

SFTP listings reject `.`/`..`, names containing path separators, absolute paths,
and empty names before they reach the UI. The requested directory is resolved
with the server's `realpath` first, so the browser always shows and builds on an
absolute path (`.` becomes the remote home), and entries come back sorted
directories first, then by name ignoring case.

SFTP drag and drop uses URL payloads only; no private binary MIME reaches other
applications. In-process drops are identified from `QDropEvent::source()` and
the source tree's current entries. Local and cached remote drags carry `file://`
URLs. A cold remote drag (files and folders) registers a one-time token with
`SftpDavServer`, a read-only WebDAV server on `127.0.0.1`, and carries
`webdav://` (KIO) or `dav://` (GVfs) URLs below `/<token>/`. The file manager
lists folders with `PROPFIND` and recreates the tree itself; every `GET` starts
one SFTP transfer into a private staging file and the response streams that
file while it grows, with the `Content-Length` taken from the transfer. Closing
a response before its last byte cancels its transfer; cancelling a drag row in
the transfer table aborts every open response of that drag and answers the next
requests with `410 Gone`. An incomplete body always ends with an aborted
connection, never a clean close. Followed symlinks are classified by listing
them and cycles show as empty folders. Other platforms keep the lazy URI-list
promise. Qt Network is linked only for this server.

Tunnels create a local listener and one direct-tcpip channel per accepted local
connection. Byte counters are updated per chunk. Stopping a tunnel aborts its
listeners and removes its statistics.

## Terminal

`scampi-terminal` uses `alacritty_terminal` as the screen model. The Qt widget
polls frames, paints cells, sends keyboard input and resizes, and keeps its own
selection/clipboard presentation. It also forwards OSC 52 copies to the system
clipboard and answers remote queries (device attributes, cursor position).
Inside tmux, scrolling and selection belong to tmux: the attach command turns
on tmux's mouse mode for the session and the widget only reports mouse events.

Paste upload and drag-and-drop rules live in Rust helpers so filename and size
validation are testable without a window.

## RDP

RDP is an external-process backend:

- Linux: `xfreerdp` (configurable via the existing backend detection)
- Windows: `wfreerdp` when available, otherwise `mstsc`

Configuration is validated before launch. Password protection uses the platform
mechanism; passwords are never placed in logs. Exit codes and the tail of the
RDP log are classified into user-facing errors.

## Bitwarden

The official `bw` CLI replaces the Python end-to-end crypto client. Scampi:

- configures the cloud server or a self-hosted HTTPS URL
- logs in with password and optional 2FA method/code
- stores the unlocked CLI session in the OS keyring
- lists, creates, edits, and deletes `[Scampi]` / `[Remmona]` secure notes
- sanitizes pulled fields before they reach SQLite or command lines
- resolves conflicts using the newer `updated_at` timestamp
- excludes local-only `last_error`, `last_error_at`, and `host_fingerprint`

The CLI must be installed (`bw`). The app does not implement the Bitwarden
cryptographic protocol itself.

## Network status

`scampi-network` parses `tailscale status --json`, preferring `Self.TailscaleIPs`
and falling back to the top-level list. It accepts non-object `Self` values
emitted by some CLI versions. Mutating commands (`tailscale up/down`) are invoked
directly; operator permission is required, and no `sudo`/`pkexec` prompt is
performed by Scampi.

Network info runs `ip -j addr`, `ip -j route show default` (2 s timeout each)
and the Tailscale status (local API, then the CLI, 5 s timeout each). The UI
thread never waits for it: `MainWindow::refreshNetwork()` starts one
`QtConcurrent` fetch and, while that runs, queues at most one more. Callers are
the constructor, a 10 s timer, `ip monitor` events (250 ms debounce), the
dashboard refresh button and Tailscale up/down. The first result never shows a
toast and never restarts reachability (the snapshot load already started a
round); later results restart it when the LAN/VPN changes.

## Startup and the UI thread

Rule: nothing that spawns a process or waits on a socket runs on the UI thread.
Before `show()` the window only reads settings (`config.toml`), builds widgets,
applies the theme and loads the snapshot from SQLite; the network fetch starts
on a worker and the reachability checker runs on its own thread
(`scampi-reachability`). Measurements and the decisions taken from them are in
`plans/features/startup-perf-progress.md`.

Reachability: at most one round of checks is in flight (8 concurrent, 4 s
timeout each, every 20 s). A periodic tick while a round still runs is skipped.
A new target set (`update`) aborts the running round, starts the new one at
once and restarts the 20 s schedule from there. Every `update` bumps a
generation and `poll` drops events from older ones, so a slow result can never
overwrite a newer status. The sidebar applies one poll's events in one pass and
ignores repeated statuses.

## Testing layers

| Layer | Command |
|---|---|
| Rust unit/parity tests | `cargo test --workspace --all-targets` |
| Fake SSH/SFTP/tunnel server | included in `cargo test` |
| Qt UI tests (offscreen) | `ctest --test-dir build-release` |
| Opt-in live SSH/vault | ignored tests, see [Integration testing](integration-testing.md) |

The fake SSH server exercises authentication, host-key changes, SFTP listings,
tunnel forwarding, counters, and cleanup without network access. UI tests use
`QT_QPA_PLATFORM=offscreen`; they never show a window.
