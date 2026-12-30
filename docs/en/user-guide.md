# User guide

Scampi is a desktop SSH and RDP client. The GUI is `scampi`; the companion CLI is
`scampi-cli`.

## Install and start

### Linux

Build and install to `/usr`:

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j"$(nproc)"
sudo cmake --install build-release --prefix /usr
```

Runtime packages: Qt 6 Widgets/Svg, D-Bus, and glibc. Optional tools:

- `xfreerdp` for RDP
- `tmux` for persistent terminal sessions
- `bw` for Bitwarden
- `tailscale` for network status and exit-node control

The Arch package is under `packaging/arch`.

### Windows

Run `scampi-<version>-windows-x64-setup.exe` to install for the current user (no
administrator rights needed), or extract the portable `scampi-windows-x64.zip`.
Uninstalling keeps connections and settings. To build both packages, follow
`packaging/windows/README.md`.

The GUI is `scampi.exe` and the CLI is `scampi-cli.exe`. Optional
`wfreerdp`/`mstsc`, `bw`, and `tailscale` tools are detected at runtime.

## First start and migration

Scampi uses its own `scampi` data and config directories (`Scampi` on Windows).
Existing Linux `Scampi` directories are renamed to `scampi` automatically on
first start. It does not modify the Python Remmona installation.

To import the old database and settings:

```bash
scampi-cli migrate
scampi-cli list
```

The migration keeps a copy of the legacy database next to the new `scampi.db`,
imports into it, and converts the QSettings INI to `config.toml` when present.
Existing Scampi data is replaced, not duplicated, after being saved as
`scampi.db.bak-<timestamp>`. See
[Migration from Remmona](migration-remmona.md) for flags, backups, keyring
behaviour, and rollback.

If you do not migrate, the app starts with an empty database and default
settings.

## Import from XPipe

**File → Importa da XPipe…** reads an XPipe vault (default `~/.xpipe/storage`,
on Windows `%USERPROFILE%\.xpipe\storage`) without modifying it. It imports SSH
connections, direct RDP connections (including those XPipe created from `.rdp`
files), and RDP-over-SSH connections, with their category (as group), color,
pin, tags, and notes. Passwords and key passphrases stored in the vault go to the
OS keyring. SSH gateways become jump hosts. Connections already present (same
name, host, port, and user) are skipped, so importing twice is safe.

The dialog also asks which RDP client XPipe used. It is read from XPipe's
preferences (`rdpClientType`); when they are missing it is inferred from the
operating system (mstsc on Windows and macOS, Remmina on Linux). Change it if it
is wrong:

- **mstsc / Microsoft client**: RDP connections are marked for review. mstsc may
  have kept the password only in Windows credentials, which cannot be exported,
  and it negotiated the security layer itself (Scampi sets it to Auto).
- **Remmina / FreeRDP**: Remmina uses FreeRDP like Scampi; only issues unrelated
  to the client are marked.

Fields Scampi cannot reproduce exactly are marked instead of being dropped: RD
gateways and RDP tunnels (Scampi does not tunnel RDP), `.rdp` options without an
equivalent (copied into the description), credentials from a password manager
or encrypted for another XPipe vault user, missing key files, and unsupported
SSH agents. Marked connections show ⚠ in the sidebar; the tooltip and the edit
dialog list the reasons and highlight the fields. Saving the connection clears
the marks.

Docker containers, scripts, shells, identities, VNC, and other XPipe entry types
are not imported; the dialog lists them before importing.

## Connections

The sidebar groups connections by group and shows reachability state. The
toolbar and context menu provide new, edit, duplicate, pin, delete, Explorer, tunnel,
and connection actions.

Reachability badges:

- green: reachable and verified. For SSH, the host presents the host key saved
  for that connection; for RDP, the port answers (RDP has no key to verify).
- orange: reachable but not verified. The SSH host answers, but no host key is
  saved yet. Connecting once saves the key that was checked against
  `known_hosts`, and the badge turns green.
- purple: the SSH host key differs from the saved one (server reinstalled or a
  possible MITM). Scampi refuses to connect; the card is listed under
  "DA CONTROLLARE".
- red: not reachable.
- no badge: not checked yet.

Green and orange connections count as online: they appear under
"RAGGIUNGIBILI" on the dashboard (with a matching dot), in the Online filter,
and in "open all reachable".

Keyboard shortcuts:

| Shortcut | Action |
|---|---|
| `Ctrl+Return` | Connect selected connection |
| `Ctrl+D` | Disconnect/close current tab |
| `Ctrl+F` | Open Explorer for selected connection |
| `Ctrl+B` | Show/hide sidebar |
| `Ctrl+K` | Command palette |
| `Ctrl+T` | Tunnel manager |
| `Ctrl+Shift+K` | SSH key manager |
| `Ctrl+Shift+F` | Focus sidebar search |

### SSH connection

Required fields:

- name
- host and port (default 22)
- username
- authentication: password, key file, SSH agent, or keyboard-interactive
- optional key passphrase
- optional jump host
- optional group, description, and color

SSH keys can be selected from disk. The key manager can generate, import,
inspect, export public keys, and delete managed keys. Passwords and passphrases
are stored in the OS keyring; if the keyring is unavailable, Scampi prompts for
the current session only.

The key passphrase is not requested up front: Scampi asks only when the key is
encrypted and the passphrase is missing or wrong. In the editor's “Passphrase”
field (authentication “Key file”), the “Save in keyring” checkbox controls
storage: a saved empty passphrase records that the key needs none, while
clearing the checkbox deletes the stored entry. Jump-host keys prompt the same
way when their passphrase is required.

### Jump hosts

A jump host is another saved SSH connection. Scampi connects to the jump host,
opens a direct-tcpip channel, and authenticates to the target over that channel.
The target and jump host can use different usernames, ports, and auth methods.

### Host keys

On first connection, an unknown host key is shown as pending. Verify the
fingerprint out of band before trusting it. Trusting appends the key to the
Scampi `known_hosts`.

A changed key for a host that was already known is refused and never silently
replaced. Resolve the change manually before reconnecting.

## Terminal

Each SSH connection opens a terminal tab. Tabs show connection state and session
statistics. Closing a terminal tab with its X only hides the terminal: while an
Explorer tab uses the same session it stays alive, and it ends with the last
Explorer tab. Ctrl+D ("Disconnetti") ends the session and closes its Explorer tabs.

Supported terminal behaviour includes:

- UTF-8 output and wide/combining character layout
- resize propagation to the PTY
- selection and clipboard copy/paste
- tmux sessions use tmux's own mouse mode: the wheel scrolls through
  copy-mode, dragging selects (scrolling past the edges) and copies to the
  system clipboard via OSC 52. In copy-mode keys go to tmux: press `q`/Esc or
  scroll back to the bottom to type in the shell again. Hold Shift for a local
  selection of the visible screen
- drag-and-drop upload to the current remote Explorer directory, with the configured size
  and filename limits
- tmux session creation and reconnect, on by default; turn it off with
  View > «Usa tmux per le sessioni SSH». The sidebar context menu of an SSH
  connection opens it the other way for that terminal only («Apri senza tmux»
  or «Apri con tmux»)
- ANSI colors from the standard xterm palette by default, from the active UI
  theme, or from one of the ~1000 bundled terminal schemes
  (View > Terminale > Colori > Schema colori…); colors set by the remote
  through OSC 4/10/11 always take precedence
- terminal font chosen from View > Terminale > Carattere; Nerd Font icons,
  Powerline separators and Material Design glyphs render out of the box through
  the bundled JetBrainsMono Nerd Font Mono fallback (no font installation
  needed)
- when a connection fails, the error shows «Premi R per riprovare o Invio per
  chiudere»: press R to retry or Enter to close the tab

The terminal engine is native (`alacritty_terminal`), not an embedded browser.

## Explorer

Open Explorer from the sidebar, the Connection menu, or a connected SSH tab. When
the connection has no terminal session, Scampi opens one in the background for
Explorer and closes it together with the last Explorer tab for that session.
Opening a terminal for the same connection reuses that background session —
the shell already exists — instead of authenticating twice. Explorer supports:

- directory navigation; next to each path: parent directory (↰), refresh (⟳),
  **+ Nuovo** (folder, empty file, or symbolic link), search (🔍), and open in
  terminal (>_). The remote pane starts in the remote home and always shows
  absolute paths
- the pane with focus is shown at full opacity, the other one is dimmed:
  keyboard actions apply to the focused pane
- keys: Enter opens (a single folder is entered; selected files open in their
  default program, remote files are first downloaded to a cache folder), F2
  renames (exactly one item), Delete deletes (remote: permanently, after
  confirmation; local: moved to the trash)
- a right-click context menu with every operation: open, upload/download, new,
  rename, permissions, delete, open in terminal, refresh. Right-clicking an item
  selects it; «Nuovo» creates inside a right-clicked folder, or next to a
  right-clicked file
- search filters the current folder by name in the pane where you typed; the
  search button's menu enables «Ricerca speculare» to filter both panes with
  the same text (remembered across restarts and applied to every Explorer tab).
  Escape closes the search
- open in terminal: on the remote pane a new terminal tab starts in that folder
  on the same SSH connection (no new login); on the local pane it launches
  `$TERMINAL` or the first common terminal emulator found
- upload and download, by button, context menu, or by dragging between the
  panes
- drag from the OS file manager into the remote pane to upload local files and
  folders
- drag from the local pane to the OS file manager to copy local files; drag from
  the remote pane to copy remote files and folders. Cached remote files carry
  real `file://` URLs. Otherwise Scampi offers the selection as a read-only
  WebDAV folder on `127.0.0.1`: the file manager copies it with its own
  progress while each file downloads as a «↓ File manager» row in the transfer
  queue. Cancelling the copy in the file manager stops the download; cancelling
  a «↓ File manager» row stops the whole copy in the file manager
- a resizable transfer queue with progress, speed, start/end times, and
  resizable columns that always fill the panel, plus cancellation
- a toolbar protocol selector: **SFTP** uses the native SFTP bridge (with
  serial or two-way parallel transfers); **rsync** runs the system `rsync` over
  `ssh` for uploads and downloads, including one-shot directory syncs, with
  options for archive (`-a`), compression (`-z`), and deleting extra remote
  files during directory sync (`--delete`). rsync uses the connection's SSH
  credentials; it requires `rsync` and `ssh` on the local `PATH`. Remote
  browsing, rename, delete, permissions, and new-entry actions still use SFTP.
  The symlink policy applies to both protocols.
- clipboard-paste upload
- filename validation before the request reaches the server

Terminals opened from Explorer share the connection: closing the
original terminal tab keeps the connection alive in the background while they
are open; disconnecting it (Ctrl+D) ends them too.

Remote browsing and file management use SFTP on a separate channel of the
authenticated SSH session and do not block terminal input or output. rsync
transfers use the system `ssh` client and the connection's saved credentials.

## Tunnels

The tunnel dialog creates local TCP forwarding:

- local port, or `0` for an ephemeral port
- remote host and remote port
- optional description and saved target

Created tunnels show live byte counters. Stopping a tunnel closes its local
listener and active relays. Saved tunnels are preferences, not persistent
processes; they must be started again after restarting Scampi.

## RDP

Create a connection with type RDP and provide the Windows host, port, username,
domain, resolution, fullscreen, certificate policy, network mode, and security
mode.

Scampi launches an external RDP backend:

- Linux: `xfreerdp`
- Windows: `wfreerdp` when installed, otherwise `mstsc`

The RDP tab shows the backend state and a log tail. Missing backends, certificate
errors, and authentication failures are classified into readable messages.

## Bitwarden and Vaultwarden

Install the official `bw` CLI. In the Bitwarden dialog:

1. Choose cloud or self-hosted.
2. For self-hosted, enter an `https://` URL.
3. Enter the account email and password.
4. Complete two-factor verification if requested.

Scampi stores only the unlocked CLI session in the OS keyring. It creates
`[Scampi]` secure notes for connections and reads legacy `[Remmona]` notes. Sync
is performed through the CLI.

Imported fields are sanitized: control characters, non-string values, invalid
ports, and invalid pin flags are rejected. Local-only error state and host
fingerprints are never uploaded.

If `bw` is missing, login fails with an installation message; local connections
continue to work.

## Tailscale

When `tailscale` is installed, the dashboard and status bar show backend state
and the Tailscale IPv4 address. The dashboard can request `tailscale up` or
`tailscale down`.

Tailscale normally requires the Scampi user to be an operator. Scampi does not
run `sudo` or `pkexec`; permission errors include the operator hint. Configure
operator access with Tailscale's own instructions if the toggle is refused.

## Settings, logs, and session restore

Settings are TOML at the Scampi config path. Use:

```bash
scampi-cli settings
scampi-cli paths
```

Settings include theme, terminal color source and scheme, terminal font family
and size, window size, splitter sizes, delete confirmation, Bitwarden URL/email/SSL
verification, SSH keepalive, legacy algorithm and tmux options, collapsed groups,
managed keys, and saved tunnels.

Logs are written under the Scampi data directory. Secrets are never logged.

### Crash reports

If Scampi crashes, a second instance shows a window with the report and the
“Copy error”, “Restart Scampi”, and “Open folder” actions. Reports stay in
`<data>/scampi/crashes` (the last 20 are kept). With a debugger attached the
window is suppressed, but the report is still written.

On startup, Scampi restores the previous SSH session list from
`last_session.json` after a short delay. Missing credentials trigger a prompt.
The legacy Remmona session file is not imported.

## Troubleshooting

### The keyring is unavailable

Connection credentials and the Bitwarden session cannot be saved. Scampi keeps
working and asks again when needed. Check the Secret Service/libsecret session
on Linux.

### `bw` is not found

Install the Bitwarden CLI and ensure `bw` is on `PATH` for the desktop session,
not only for an interactive shell.

### RDP window does not open

Check that `xfreerdp` (Linux) or `wfreerdp`/`mstsc` (Windows) is installed and
that the RDP tab log tail is reachable. On Wayland, verify the compositor allows
the external window.

### Tailscale toggle is refused

Scampi is not an operator, or the backend is not running. Run
`tailscale status` and configure operator access. Scampi deliberately does not
escalate privileges.

### An old host key changed

Do not delete the known-host entry blindly. Verify the new fingerprint with the
server administrator. Scampi refuses changed keys by design.

### Migration imported no settings

`scampi-cli migrate` reads `Remmona.conf`. On Windows, native QSettings may live
in the registry instead of an INI file; in that case set the few preferences
again in Scampi after migrating the database. See the migration guide.
