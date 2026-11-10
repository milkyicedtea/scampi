# P2 — Packaging, testing, and engineering

Answer under `## Answers` using the same numbers. Leave an answer blank to accept the default.

## Questions

1. Linux packaging: binary + `.desktop` + icon only, or DEB/AUR/AppImage/Flatpak? Default: binary + `.desktop` first; add formats after parity.

2. Windows: installer technology, portable exe, Start-menu/desktop shortcuts, AppUserModelID `Scampi.Scampi`, ARP entry, uninstaller, and no console window? Default: installer + portable exe with the same shortcuts and ARP entry.

3. Crate layout: single crate or workspace (`core`, `ssh`, `sftp`, `bitwarden`, `ui`, `cli`)? Binary name/version? Default: workspace; binary `scampi`; version tracks the Python port target.

4. Async model: tokio runtime plus UI event loop; DB/SFTP/RDP on blocking threads; explicit cancellation/shutdown ordering? Default: tokio core + bounded channels + dedicated DB thread.

5. Secrets handling: use `zeroize`/`secrecy` and improve on Python’s immutable-string caveat, or preserve exact behavior? Default: improve; never log secrets.

6. Dependency policy: MSRV, edition, `unsafe` policy, vendored xterm.js, and license compatibility with GPL-3.0-or-later. Default: current stable, edition 2024, `unsafe` only at FFI boundaries, vendored xterm.js.

7. Test parity: reproduce the 200 test functions / 297 parametrized cases, or port behavior tests only? Add GUI tests, fuzzing for parsers/crypto, and real SSH/RDP/Vaultwarden integration tests? Default: port behavior tests; add golden tests for crypto/netinfo/tmux/RDP; no GUI test requirement.

8. CI matrix: Linux X11, Linux Wayland, and Windows; are Windows installer/shortcut tests in scope? Default: Linux + Windows build/test; installer smoke test on Windows.

9. Documentation: keep an `ARCHITECTURE.md` equivalent, and in Italian or English? Code comments language? Default: English architecture doc; Italian UI strings.

10. Definition of done: a written parity checklist signed off per feature, or “all current tests pass and smoke scenarios work”? Default: written checklist plus real smoke scenarios.

## Answers

1.
2.
3.
4.
5.
6.
7.
8.
9.
10.