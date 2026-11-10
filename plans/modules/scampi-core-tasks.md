# Scampi Rust port — core slice

## Done

- [x] Create Cargo workspace with core/storage/CLI crates.
- [x] Resolve Linux/Windows application paths with `Scampi` capitalization.
- [x] Migrate Python QSettings INI to TOML with timestamped backup.
- [x] Create the SQLite schema, including columns absent from old Python DBs.
- [x] Import groups, tags, connections, and tag links from a Python `remmona.db`.
- [x] Back up the legacy DB before import.
- [x] Provide `scampi migrate|list|settings|paths` commands.
- [x] Add settings and legacy-import tests.

## Next

- [x] Decide the UI boundary: Qt Widgets + C++ presentation shim, Rust core.
- [x] Add the Qt Widgets desktop shell and connection sidebar.
- [x] Add SSH with `russh` feeding the `alacritty_terminal` session.
- [x] Add interactive host-key trust and `known_hosts` learning.
- [x] Add storage CRUD for connections and groups.
- [x] Add OS keyring access with legacy `remmona` service fallback.
- [ ] Add SSH agent authentication.
- [x] Add `russh-sftp` operations: list, mkdir, rename, recursive delete, upload, download.
- [x] Add SSH local port forwarding with start/stop.
- [x] Add background reachability checks with per-connection SSH fingerprints.
- [x] Add LAN/VPN network info parser.
- [x] Add Bitwarden backend via the official `bw` CLI.
- [x] Add RDP backend via external FreeRDP (Linux).
- [x] Add Linux release/install packaging and Arch PKGBUILD.
- [x] Add Linux + Arch CI.
- [ ] Add Windows build/installer CI.
