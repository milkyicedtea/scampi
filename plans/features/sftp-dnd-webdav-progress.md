# SFTP drag to the file manager over WebDAV — progress

## 2026-12-02

Replaced the loopback HTTP export with a read-only WebDAV server so remote
directories can be dragged too and cancellation works in both directions.

### Final behaviour

- Remote pane → file manager, cold cache: the drag carries `webdav://` (KIO) or
  `dav://` (GVfs) URLs below a per-drag token on `127.0.0.1`. Files and folders
  both work; the file manager lists folders with `PROPFIND` and fetches files
  with `GET`.
- Each `GET` enqueues one transfer («↓ File manager» row) into a private staging
  file; the response streams it while it grows, so the file manager shows real
  progress. Drag rows do not reload the panes.
- File manager cancels → the socket closes before the last byte → that transfer
  is cancelled and its staging file removed.
- Scampi cancels a drag row → every open response of that drag aborts, later
  requests answer `410 Gone`.
- Transfer error → `502` before the headers, aborted connection after.
- Cache hits keep `file://` URLs; platforms without a WebDAV-capable file
  manager keep the lazy URI-list promise.

### Notes

- `Content-Length` comes from the transfer's own `stat`, so headers wait for the
  transfer to start; empty files use the final size.
- A response whose body got every byte while the transfer is still closing is
  not treated as a cancel.
- Followed symlinks come back from listings as links (`lstat`); the server lists
  them to tell folders from files and shows cycles as empty folders.
- `SftpTransferOptions` replaced the positional `enqueueTransfer` arguments;
  partial designated initializers are avoided because GCC's
  `-Wmissing-field-initializers` and clang-tidy's
  `readability-redundant-member-init` conflict on them.

### Verification

- `just build`.
- clang-tidy + clazy on the two changed sources: no findings in new code.
  `sftp_browser.cpp` still has pre-existing clang-tidy findings in untouched
  code (`retrieveData`, `lookupDragCache`, `beginDragExport`,
  `exportForDragBlocking`, `maybeFinishDragExport`) and clazy
  `range-loop-detach` warnings in `retrieveData` and `externalDropEntries`.
- `scampi_ui_tests sftpDavServerStreamsAndCancels sftpBrowserSupportsDragAndDrop
  sftpBrowserPanesFilterAndKeyboard` — 5 passed.

### Open

- Manual check with a real file manager: directory copy, cancel from the file
  manager, cancel from the transfer table.
