# XPipe import — progress

## 2026-11-10

- XPipe stores every connection in its own vault; Remmina and mstsc only receive
  a temporary `.remmina` file or a session `TERMSRV/host` credential at launch.
  The import therefore reads the vault only. The RDP client (global XPipe
  preference `rdpClientType`) decides which fields are marked for review.
- `ssh`, `rdpSimple`, `rdpTunnel` layouts: open-source core plus serialized
  field names of XPipe's closed `io.xpipe.ext.proc` module (checked against
  XPipe 24.10, commit `95be5ac`). The format is internal to XPipe and may change.
- Verified on a real vault: 4 SSH connections with passwords, 43 unsupported
  entries (docker, scripts, shells).
- Not imported: docker/scripts/shells/VNC/RD gateways/identities as standalone
  entries, `sshConfigHost` (lives in `~/.ssh/config`), locked-vault secrets.
