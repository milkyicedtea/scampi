# Scampi Rust port — progress

## 2026-11-03

- Created the workspace and the first vertical slice: settings migration, legacy
  SQLite import, and a CLI to exercise both.
- The Rust port uses a separate `scampi.db`; the Python DB is only read and
  copied to a backup. This preserves the existing installation.
- Logging currently uses `env_logger`; rotating file logging is not wired yet.
- SSH, keyring, Bitwarden, and RDP are intentionally not scaffolded as stubs.
- UI boundary resolved: Qt Widgets/C++ presentation, Rust core, C ABI bridge.
