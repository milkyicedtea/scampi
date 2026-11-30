# SFTP system drag and drop — progress

## 2026-12-01

Implemented OS ↔ SFTP browser drag and drop.

### Final behaviour

- OS file manager → remote pane uploads through the existing transfer queue.
- Remote pane → OS file manager:
  - warm cache: immediate drag with real `file://` URLs;
  - cold files: loopback HTTP URL; KIO shows «Download Here», the drop lands
    immediately, and the first `GET` starts the background export. The response
    carries the complete file after the `.part` file is published;
  - if the target never requests the file, the export runs in the background and
    leaves the cache paths on the clipboard for `Ctrl+V`.
- Local ↔ remote pane still uses the in-app transfer path.
- Transfer rows show the final filename and a vertically centered progress bar.

### Bugs found during the work

- The private binary MIME `application/x-scampi-sftp-items` was offered to KIO,
  which saved its bytes as `pasted file` / `.bashrc` content.
- Putting `text/uri-list` first was not enough; KIO still preferred the private
  payload.
- A private `scampi-sftp:` URI scheme made Dolphin show «Create Link Here», so
  the first drag did not copy.
- A lazy URI-list promise started the export during hover and blocked the drag
  until the export finished, so the user could not drop.

### Verification

- `just build`
- `QT_QPA_PLATFORM=offscreen ./scampi_ui_tests sftpBrowserSupportsDragAndDrop
  sftpBrowserPanesFilterAndKeyboard` — 4 passed.
- Manual KDE/Dolphin check: first cold drop downloads the complete file with the
  correct name and content.

### Open

- Directory cold drags use the waiting URI-list promise; consider an archive
  export (zip/tar) for the HTTP path.
- Stream HTTP response bytes while the export is still running to show download
  progress in the target.
- Tests do not drive real DnD or the loopback server; they cover URL routing and
  the existing SFTP UI only.
