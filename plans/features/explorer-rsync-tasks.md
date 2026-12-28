# Explorer with SFTP and rsync — tasks

Goal: fix transfer-panel lag, turn the SFTP panel into a protocol-aware Explorer
with rsync transfers, and split the 2k-line browser source into general and
per-protocol files.

## Task #21 — transfer panel lag

- [x] Coalesce Rust progress wake-ups through a single 50 ms poll timer instead
      of repainting on every 64 KiB chunk wake-up.

## Task #22 — Explorer and rsync

- [x] Rename `SftpBrowserWidget`/`sftp_browser.*` to `ExplorerWidget`/
      `explorer_widget.*`; update menu, tab title, sidebar action, and dialogs.
- [x] Add a toolbar protocol selector (SFTP / rsync), keep the symlink policy
      shared, and show protocol-specific options:
      - SFTP: serial / two-way parallel transfer policy.
      - rsync: archive (`-a`), compression (`-z`), delete extra files
        (`--delete`, directory jobs only).
- [x] Add rsync transfers over the existing connection: system `rsync` + `ssh`,
      key/agent/password/passphrase/jump credentials, askpass helper with
      secrets kept out of disk, progress/speed parsing, cancellation, and
      single-job directory synchronization.
- [x] Keep SFTP for remote browsing and metadata operations; wire rsync into
      uploads, downloads, drag exports, WebDAV downloads, and open-file cache
      downloads through the shared transfer queue.
- [x] Split implementation:
      - `explorer_widget.*`: general state, local pane, drag/drop/WebDAV, menus.
      - `explorer_ui.cpp`: toolbar/panes/transfer panel construction.
      - `explorer_transfer.cpp`: shared queue, progress throttling, cancellation.
      - `explorer_sftp.cpp`: SFTP remote operations and transfer engine.
      - `explorer_rsync.*`: rsync command builder, askpass, process engine.
      - `explorer_format.hpp`: shared size/speed formatting.
- [x] Update EN/IT user guides and add UI tests for protocol options and rsync
      argument generation.

## Task #23 — rsync status stuck on «Avvio…»

- [x] Parse progress lines with any unit (B/s to PB/s, any case) and either
      locale's digit grouping and decimal point; request plain byte counts.
- [x] Read each update as it arrives and leave «Avvio…» on the first output.

## Task #24 — transfer columns fill the panel

- [x] Split the table width by proportional shares, keep columns resizable, and
      scroll sideways only below the minimum widths.
