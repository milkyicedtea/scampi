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
