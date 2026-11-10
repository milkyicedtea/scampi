# Scampi documentation

Scampi is the Rust/Qt replacement for the Python Remmona SSH/RDP client.
The desktop application is `scampi`; the migration and inspection CLI is
`scampi-cli`.

## English

- [Architecture](en/architecture.md)
- [User guide](en/user-guide.md)
- [Migration from Remmona](en/migration-remmona.md)
- [Integration testing](en/integration-testing.md)

## Italiano

- [Architettura](it/architettura.md)
- [Guida utente](it/guida-utente.md)
- [Migrazione da Remmona](it/migrazione-remmona.md)
- [Test di integrazione](it/test-integrazione.md)

## Source layout

```text
crates/scampi-core          paths, settings, shared errors
crates/scampi-storage       SQLite schema, CRUD, legacy import, review marks
crates/scampi-xpipe         read-only XPipe vault import (SSH/RDP)
crates/scampi-credentials   OS keyring, Python service fallback
crates/scampi-ssh           russh sessions, exec, SFTP, tunnels, keys
crates/scampi-terminal      alacritty_terminal screen model and tmux helpers
crates/scampi-rdp           FreeRDP/mstsc launch, validation, exit classification
crates/scampi-bitwarden     bw CLI integration and synchronization
crates/scampi-network       netinfo, Tailscale parsing and commands
crates/scampi-reachability  TCP reachability and host-key fingerprint checks
crates/scampi-bridge        C ABI used by the Qt desktop shell
crates/scampi-cli           scampi-cli
apps/desktop                Qt Widgets C++ shell
```
