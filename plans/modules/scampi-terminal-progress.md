# Scampi terminal — progress

## 2026-11-04

- `alacritty_terminal 0.26.0` is usable as a native emulation core: `Term::renderable_content`,
  `Cell { c, fg, bg, flags }`, `TermMode`, alternate screen, scrollback, selection.
- Added `crates/scampi-terminal` with `TerminalSession`; it is transport-agnostic and
  will be fed by `russh`.
- Verified:

```text
cargo test -p scampi-terminal   3 passed
cargo clippy --workspace --all-targets -- -D warnings   clean
cargo test --workspace --all-targets                    10 passed
```

- The alacritty *binary window* cannot be embedded in a Qt widget portably; the
  alacritty *emulation core* is embedded instead. Qt supplies the widget,
  rendering, and input mapping.

## 2026-11-24 — tmux mouse mode

- Problem: the wheel ran `tmux copy-mode` over a separate exec channel while
  selection stayed local. Keys typed after scrolling went to copy-mode, and the
  selection could not follow tmux's history (the alternate screen has no local
  scrollback).
- Now tmux owns scrolling and selection: the attach command creates the session
  detached when missing, runs `set-option mouse on` for that session only and
  attaches; every `-t` uses `=name` (a bare name also matched `remmona-12` for
  `remmona-1`). The widget reports wheel/left/middle events as for any app.
- `scampi-terminal` replaces `VoidListener`: OSC 52 copies reach the Qt
  clipboard (`Osc52::OnlyCopy`, paste requests ignored) and query answers
  (`PtyWrite`: DA, DSR/CPR) go back to the session.
- Removed: `SshSession::scroll`, `Command::Scroll`, `scampi_ssh_scroll`, the
  copy-mode version probe and the test-only `tmux_scroll_simple`,
  `tmux_diagnostic_command`, `wheel_event_bytes`.
- Copy-mode keeps tmux's standard key handling: `q`/Esc or scrolling back to
  the bottom returns to the shell; Shift keeps local selection/scroll.
- Verified:

```text
cargo clippy --workspace --all-targets -- -D warnings   clean
cargo test -p scampi-terminal -p scampi-ssh -p scampi-bridge   all passed
just build                                               no warnings
ctest -R scampi_ui_tests                                 passed
```

- First manual run: no tmux scrolling at all. Cause: `set-option -t =name`
  failed (`no such session`): set-option takes a pane target and `=name` is
  only resolved as a session with a trailing colon (`=name:`); `2>/dev/null`
  hid it, so `mouse` stayed off. Checked with a static tmux 3.7b under a PTY:
  with `=name:` tmux enables 1000/1002/1006, the SGR wheel enters copy-mode,
  a drag held on the top row scrolls the history and the release sends OSC 52.
  New test `tmux_attach_command_turns_on_mouse_in_real_tmux` runs the command
  against a private real tmux when one is on PATH.
