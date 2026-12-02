# SFTP drag to the file manager over WebDAV — tasks

Goal: dragging remote files **and directories** from the SFTP browser to the
system file manager copies them with real progress in the file manager, and a
cancellation on either side stops the other one.

Replaces the loopback HTTP export of `sftp-drag-drop` (files only, response sent
after the whole export).

## Decisions

| Problem | Choice |
|---|---|
| Directories | read-only WebDAV collection on loopback: the file manager lists it with `PROPFIND` and recreates the tree itself |
| URL scheme | `webdav://` when the desktop uses KIO, `dav://` (GVfs) elsewhere; other OSes keep the lazy URI-list promise |
| Data path | one SFTP transfer per `GET`, started on demand, into a private staging file; the response streams the file while it grows |
| Response size | `Content-Length` from the transfer's own `stat` (`TransferStatus.total`), or the final file size for empty files; headers wait for it |
| Integrity | never close a body short of `Content-Length` cleanly: an incomplete body is always an abort (RST); a final size different from the announced one aborts too |
| File manager cancels | a socket that closes before its body is complete cancels that transfer |
| Scampi cancels | cancelling a drag row in the transfer table cancels the whole drag: open bodies abort, later requests get `410 Gone` |
| Transfer error | `502` before the headers, abort after; the drag stays usable for the other files |
| Writes | read-only: everything except `OPTIONS`, `PROPFIND`, `GET`, `HEAD` is `405` |
| Symlinks | the browser's «Symlink» policy at drag time; followed links are classified by trying to list them, cycles show as empty folders |
| Connection reuse | `Connection: close` on every response |
| Staging | `CacheLocation/sftp-dav/<browser id>/<n>/<name>`, removed when the response ends; the browser removes its root on close and prunes roots older than a day |
| Security | `127.0.0.1` only, random per-drag token in the path, tokens expire after 30 idle minutes |

## Phase 1 — server

- [x] `SftpDavServer` in its own files, independent of the browser: a lister and
      a downloader are injected.
- [x] HTTP/1.1 request parsing with header/body limits; body read before replying.
- [x] `OPTIONS` (`DAV: 1`), `PROPFIND` depth 0/1 (`207 Multi-Status`, default
      `DAV:` namespace), `HEAD`, `GET`, `405` for the rest.
- [x] Per-drag token with roots, listing cache, symlink policy, cycle guard.
- [x] Streaming `GET` from the growing staging file with socket back-pressure.
- [x] Cancellation both ways and token-wide cancel.

## Phase 2 — browser integration

- [x] Drag entries carry size and modification time.
- [x] Remote drags offer WebDAV URLs for files and directories; cache hits keep
      `file://` URLs; the lazy promise stays as fallback.
- [x] Transfer options struct (`openWhenDone`, `publishPath`, label, progress and
      finish callbacks, pane refresh).
- [x] Drag rows labelled «↓ File manager»; they don't reload the panes.
- [x] Single cancel path for one job (`cancelJob`).
- [x] Remove `SftpDragServer` and the HTTP URL provider.

## Phase 3 — tests and docs

- [x] UI test driving the server over a loopback socket with a fake lister and
      downloader: `OPTIONS`, `PROPFIND`, streaming `GET`, peer cancel, Scampi
      cancel, `405`, unknown token.
- [x] Architecture and user guide (en/it).

## Verification

- [x] `just build`.
- [x] clang-tidy and clazy (level 1) on `sftp_dav_server.cpp` and
      `sftp_browser.cpp`: no findings in the new code.
- [x] `scampi_ui_tests sftpDavServerStreamsAndCancels
      sftpBrowserSupportsDragAndDrop sftpBrowserPanesFilterAndKeyboard`.
- [ ] Manual: drag a directory from the remote pane to the file manager, cancel
      from both sides.
