# Scampi desktop UI — tasks

## Done

- [x] Add `scampi-bridge` static library with a C ABI (`snapshot`, `paths`, `version`).
- [x] Show connections/groups from the Scampi DB through the Rust bridge.
- [x] Add `QMainWindow` shell with sidebar, tab area, dashboard tab, menu bar, status bar.
- [x] Port Catppuccin Mocha/Latte palettes and the global stylesheet.
- [x] Add the two-line sidebar delegate with avatars, protocol chips, pinned stars, group headers.
- [x] Add search plus SSH/RDP filters.
- [x] Add dashboard connection cards and `FlowLayout`.
- [x] Add runtime dark/light theme switching.
- [x] Add `--smoke-test` mode and verify against a migrated DB offscreen.

## Next

- [x] Add the SSH terminal tab: Qt `TerminalWidget` renders `alacritty_terminal` frames; `russh` transport.
- [x] Add interactive host-key confirmation and known_hosts learning.
- [x] Add keyring-backed credential prompts.
- [x] Persist theme, window size, and splitter geometry.
- [x] Add connection create/edit/delete/duplicate and group CRUD.
- [x] Add sidebar context menus, pin toggle, move-to-group, and add button.
- [x] Add close confirmation, last-session save, and startup restore.
- [x] Add terminal selection/copy, mouse reporting, bracketed paste, and tmux.
- [x] Add SFTP browser and SSH tunnel dialog.
- [x] Open SFTP directly from the sidebar or Connection menu: with no terminal
      session, a hidden session serves the browser and closes with the last
      SFTP tab. Opening a terminal afterwards promotes that session instead of
      authenticating twice.
- [x] Add drag-and-drop transfers between the SFTP local and remote panes, with larger rows.
- [x] Fix SFTP downloads, canonical sorted remote listings, parent-directory
      buttons, transfer start/end times, and a compact drag chip.
- [x] SFTP browser: Enter/F2/Delete keys, right-click context menu with every
      operation, per-pane «+ Nuovo» (folder/file/symlink), refresh and search
      beside the path (optional mirror search), focused-pane dimming, and
      «Apri nel terminale» (remote: new shell on the same connection; local:
      system terminal emulator).
- [x] Add reachability badges and the online filter.
- [x] Add dashboard sections and LAN/VPN network strip.
- [x] Add RDP UI on top of external FreeRDP.
- [x] Add Bitwarden sync through the official `bw` CLI.
- [x] Package Linux with desktop entry, AppStream, icon, fonts, license, CLI.
- [x] Add an Arch PKGBUILD that builds from the checkout.
- [x] Add Linux + Arch CI workflow.
- [x] Add the `ssh_tmux` setting (View menu) and the sidebar «Apri con/senza tmux» override.
- [ ] Windows packaging verification and CI runner.
- [ ] `.desktop` uninstall/cleanup and distro repos.
