# Explorer with SFTP and rsync — progress

## Implemented

- `fix(sftp): throttle transfer progress UI updates` — 50 ms single-shot timer
  coalesces progress wake-ups in the transfer panel.
- Explorer rename and protocol selector with SFTP/rsync options.
- rsync upload/download engine using system `rsync` over the connection's SSH
  credentials; directory jobs sync in one pass, with safe `--delete` handling,
  askpass authentication, progress/speed parsing, and cancellation.
- Split `sftp_browser.cpp` (2376 lines) into `explorer_widget.cpp` (general),
  `explorer_ui.cpp`, `explorer_transfer.cpp`, `explorer_sftp.cpp`,
  `explorer_rsync.cpp`, and `explorer_format.hpp`.

## Verification

- `just build` — passed.
- `just test` — Rust workspace and Qt UI suites passed (including
  `explorerProtocolOptionsAndRsyncArgs` and the existing SFTP drag/drop/DAV
  tests).
- `just lint` — clazy level 1, clippy, and clang-tidy passed.
- Manual rsync argument smoke against the installed `rsync` with a local fake
  SSH shim verified trailing-slash directory upload/download semantics and
  progress2 output parsing.
