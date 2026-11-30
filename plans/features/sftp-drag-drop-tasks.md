# SFTP system drag and drop — tasks

Goal: drag files in both directions between the OS file manager and the SFTP
browser without blocking the GUI thread or the backend.

- OS file manager → remote pane: upload.
- Remote pane → OS file manager: download.
- Local pane ↔ remote pane: unchanged in-app transfer.
- Local pane ↔ OS file manager: ordinary local copies.

## Decisions

| Problem | Choice |
|---|---|
| In-process drop routing | `QDropEvent::source()` + the source tree's current entries; no private binary MIME |
| Warm remote → OS | real `file://` URLs from the drag cache |
| Cold remote → OS | loopback `QTcpServer` on `127.0.0.1`; KIO sees HTTP URLs as «Download Here» and copies them |
| Export execution | existing transfer queue; `.part` download then atomic publish into the cache |
| Export start | first HTTP `GET` from the target, i.e. after the drop |
| Target never asks for data | background export + `file://` paths on the clipboard (`Ctrl+V`) |
| Directories | lazy `text/uri-list` promise fallback (may wait for the export) |
| Cache lifetime | 30-minute freshness, 1-day cleanup; keyed by session pointer + remote path |

## Phase 1 — drag protocol

- [x] Remove `application/x-scampi-sftp-items`; KIO saved it as file content.
- [x] Route in-process drops through `QDropEvent::source()`.
- [x] Keep same-pane drops rejected (local→local, remote→remote).
- [x] Accept OS file URLs on the remote pane (upload) and reject them on the
      local pane.
- [x] Keep only standard `text/uri-list` / `text/plain` formats.

## Phase 2 — export cache

- [x] Add `sftp-drag` cache under `QStandardPaths::CacheLocation`.
- [x] Download to `.part`, publish by rename.
- [x] Export through the existing transfer queue with progress and cancellation.
- [x] Add per-job `publishPath` / `onFinished` and notify cancelled jobs.
- [x] Deduplicate against warm cache entries and expire stale ones.

## Phase 3 — OS integration

- [x] Add `SftpDragServer` (`QTcpServer`, loopback, random port and token).
- [x] Offer HTTP URLs for cold remote files; KIO performs `Download Here`.
- [x] Start the export on the first `GET`; hold the request until files publish.
- [x] Serve complete files with `Content-Length`, `Content-Disposition`, and a
      write pump that does not buffer the whole file.
- [x] Fall back to the lazy URI-list promise for directories.
- [x] Link `Qt6::Network`.

## Phase 4 — UI details

- [x] Show the final name in the transfer table, not the `.part` staging name.
- [x] Center the progress bar vertically in its cell.

## Verification

- [x] `just build`.
- [x] `QT_QPA_PLATFORM=offscreen ./scampi_ui_tests
      sftpBrowserSupportsDragAndDrop sftpBrowserPanesFilterAndKeyboard`.
- [x] Manual KDE/Dolphin check: first cold drop shows «Download Here» and the
      copied file has the correct name and content.

## Known limits

- Directory drags still use the waiting promise path; only files use the HTTP
  proxy.
- The HTTP response is sent after the export completes, so the target waits
  without body bytes until then.
- A second cold export while another drag export is running returns 502 to the
  target.
- The loopback server has no authentication beyond the random one-time token and
  binds only to `127.0.0.1`.
