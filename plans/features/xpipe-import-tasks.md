# XPipe import

## Done

- [x] Decrypt XPipe vault nodes (`vaultkey` Argon2id + AES-GCM, internal secrets).
- [x] Map `ssh` entries: host, port, identity (`inPlace`/`ref`), key files,
      agents, gateways → jump hosts, categories → groups, tags, color, pin, notes.
- [x] Map `rdpSimple` (also created by XPipe's `.rdp` import) and `rdpTunnel`,
      including `DOMAIN\user`, `domain`, and `.rdp` `additionalOptions`.
- [x] Detect XPipe's RDP client from `settings/preferences.json`, fall back to
      the OS, let the user override it in the import dialog.
- [x] Persist per-field review marks (`connections.review_marks`) for anything
      Scampi cannot reproduce; mstsc-launched RDP entries mark password and
      security.
- [x] Show marks: ⚠ in the sidebar, tooltip, dialog banner, highlighted fields;
      saving the connection clears them.
- [x] Desktop menu **File → Importa da XPipe…** with vault preview.

## Next

- [ ] RDP over SSH tunnel in Scampi, so `rdpTunnel` and SSH gateways for RDP
      import without review marks.
- [ ] Import `inPlaceKey` identities by writing the key to a managed key file
      (needs a Scampi-owned key directory).
