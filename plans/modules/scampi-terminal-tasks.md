# Scampi terminal — tasks

## Done

- [x] Add `scampi-terminal` on top of `alacritty_terminal 0.26`.
- [x] Own the VT parser, grid, scrollback, alternate screen, cursor, and modes.
- [x] Expose a row-major `TerminalFrame` with resolved RGB cells.
- [x] Add Catppuccin Mocha terminal palette and ANSI/indexed color resolution.
- [x] Tests: plain text, ANSI colors, alternate screen, resize.
- [x] Add a C ABI `ScampiFrame`/`ScampiCell` buffer.
- [x] Add the Qt `TerminalWidget`: QPainter rendering, cursor, scroll, basic keys.
- [x] Add `russh` PTY sessions: password/key auth, shell, write, resize, close.
- [x] Wire double-click/dashboard activation to an SSH terminal tab.
- [x] Add selection, copy, context-menu copy/paste, and copy-on-select.
- [x] Add mouse reporting (SGR/X10 click, drag, motion, wheel).
- [x] Add bracketed paste.
- [x] Add tmux persistent sessions.
- [x] Hand scrolling and selection inside tmux to tmux's mouse mode (exact
      session targets, OSC 52 copy, query replies, middle-button reporting).

## Next

- [ ] Add scrollback selection beyond the visible viewport.
- [ ] Add mouse focus events, UTF-8 mouse, and pixel-precision mouse modes.
- [ ] Add damage tracking and a glyph cache for large terminals.
- [ ] Add `russh-sftp`.
