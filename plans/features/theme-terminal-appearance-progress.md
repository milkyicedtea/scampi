# Themes, terminal colors and Nerd Font support -- progress

## 2026-11-17 -- investigation, no code changed

- Scampi already honors dynamic colors set by the remote: `frame()` passes
  `alacritty_terminal`'s `Colors` into `resolve_named`, so OSC 10/11/foreground/
  background/cursor win over the theme. Two gaps were found:
  - `resolve_named` maps `NamedColor::Bright*` to `palette.ansi[0..7]`, so SGR
    90-97 and indexed 8-15 use the normal half of the palette.
  - `resolve_color` bypasses `Colors` for `Color::Indexed(16..=255)`, so OSC 4
    overrides of the extended palette are ignored.
- Interpreted "colori del terminale remoto" as standard xterm ANSI colors, not
  theme-remapped. New `TerminalColors::Standard` is the default; `Theme` keeps
  the previous behavior. The assumption is documented in the tasks file.
- Nerd Font rendering was tested with a throwaway Qt 6.12 harness on this
  machine (Symbols Nerd Font Mono installed, primary `monospace` = Noto Sans
  Mono):
  - automatic fallback renders U+E0B0 scaled into the 9x20 primary cell
    (ink 0..8 x 1..19);
  - explicitly adding `Symbols Nerd Font Mono` to `QFont::setFamilies` makes
    QFontMetrics report a 15 px advance and draws the glyph at native size
    (ink 0..8 x 2..16 inside a 9x20 rect), i.e. it is clipped.
  - Conclusion: keep automatic fallback, and only add fixed-pitch text Nerd
    Fonts (`* Nerd Font *`, not `Symbols *`) to the explicit chain. A patched
    `*Nerd Font Mono` text font has cell-compatible metrics.
- Current terminal font is `QFontDatabase::systemFont(FixedFont)` with a fixed
  11 pt size and no UI to change it. Terminal ANSI palettes are hardcoded in
  `terminal_widget.cpp` (duplicating `TerminalPalette::mocha/latte`).
- Theme state is a single `bool m_light` in `MainWindow`, plus persistence as
  `"light"`/`"dark"`. Tokens live in `Palette` and the QSS template, so adding
  two neutral palettes needs no stylesheet change; only `Palette` gains the
  theme name and terminal palette.
- `TerminalSession.palette` is only used at frame-resolution time, so a live
  palette switch via `set_palette` recolors existing cells without losing the
  session. `frameDamage` compares fg/bg, therefore `refreshFrame()` repaints the
  changed area.
- Plan: `theme-terminal-appearance-tasks.md`.

## 2026-11-18 -- implemented

All planned tasks applied. Verification run on this machine:

- `cargo test -p scampi-core -p scampi-terminal` (settings parity + 4 new
  terminal color tests),
- `cargo clippy --workspace --all-targets` clean,
- `cmake --build build` clean, `ctest` passes (22 UI test cases),
- `scampi --settings-smoke-test` and `scampi --terminal-smoke-test` with an
  isolated `XDG_*` tree: the new keys are written to TOML,
- `scampi --smoke-test` with `theme = "catppuccin-latte"` / `"light"` reports
  light and with `catppuccin-mocha` reports dark, so the id mapping reaches the
  Qt side.

Deltas from the written plan:

1. `TerminalTab::applyPalette` was private; `MainWindow::applyTheme` now calls
   it for live recoloring, so it moved to the public block.
2. `Palette::name` is set in all four factories (`Scuro`, `Chiaro`,
   `Catppuccin Mocha`, `Catppuccin Latte`); the dashboard meta label prints it.
3. `TerminalWidget::setPalette` was renamed `applyPalette` to avoid overloading
   `QWidget::setPalette(QPalette)`.
4. `setTerminalFont` does not force `m_terminalSize = QSize()`: paint and
   `frameDamage` read `QFontMetrics` on every call, and `resizeTerminal()`
   already reflows only when the column/row count changes, so no spurious PTY
   resize.
5. Nerd Font candidates are sorted before being appended to `QFont::families`;
   `QFontDatabase::families()` order is installation order.
6. The View menu keeps icons: `Tema` and `Terminale` submenu actions are in
   `m_menuIcons` (`sun`, `terminal`), and the menu-icon test now expects those
   instead of the removed `Tema chiaro` action.

Not done (unchanged from the plan): bundling a Nerd Font under
`apps/desktop/resources/fonts/`. Automatic Qt fallback plus the explicit
fixed-pitch Nerd Font chain covers the rendering requirement.

## 2026-11-18 -- Nerd Font rendering, second pass

Reference projects (checked from source):

- WezTerm bundles `assets/fonts/SymbolsNerdFontMono-Regular.ttf` (plus JetBrains
  Mono and Noto Color Emoji) and adds it to the default fallback, so no patched
  text font is needed.
- Alacritty bundles no TTFs; `renderer/text/builtin_font.rs` only draws box
  drawing/block glyphs. Nerd Font coverage comes from system fonts.
- oh-my-pi bundles no icon font: it ships a Nerd Fonts name→codepoint catalog
  (`nerd-font-glyphs.txt`, generated from `glyphnames.json`) and a pixel font
  (`Silver.ttf`) used as CJK/Unicode bitmap fallback. Icons are drawn by the
  user's terminal.

Measured on this workstation (Qt 6.12, primary `monospace` → Noto Sans Mono,
cell 9x20, 11 pt):

- `Symbols Nerd Font Mono` glyphs advance 1 em (15 px) and their ink is 9x13 to
  9x15, so per-cell painting does not clip them, but powerline separators leave
  2 px gaps top/bottom.
- `JetBrainsMono Nerd Font Mono` advances 0.6 em (9 px, the cell width) and its
  `E0B0` ink is 9x20, i.e. it fills the cell and connects across rows.

Bug found in the first pass: `QFont::setFamilies({"monospace", "X Nerd Font"})`
loses the generic `monospace` alias (all text switched to the NF font) and
`QFontMetrics::height()` then came from the last family (20.42 → 19.80), so the
cell grid changed when a patched font was installed.

Fix:

- removed `addNerdFontFallbacks`/`setFamilies`;
- bundled `JetBrainsMonoNerdFontMono-Regular.ttf` (Nerd Fonts 3.4.0, 2.4 MB) in
  `apps/desktop/resources/fonts/`, registered in `main.cpp`, license
  `LICENSE-NerdFonts.txt` installed;
- `glyphFont()` checks the *primary* engine with `QRawFont::fromFont(font)
  .supportsCharacter()` (QFontMetrics::inFontUcs4 also consults fallbacks and
  is useless here) and paints private-use codepoints the terminal font lacks
  with the bundled font at the same point size; glyphs wider than the cell are
  scaled instead of clipped.

Verification: offscreen render of the cell path shows `E0B0`/`E0B2`/`E0B4`
filling 9x20 and connecting across rows, icons `F015`/`F07B`/`F121`/`F0001` at
9x8-9x9 centred in the cell. `ctest` 23/23, including a new
`bundledNerdFontCoversIcons` that asserts the resource loads and covers
`E0B0`/`F015`/`F0001`.

## 2026-11-18 -- terminal color schemes

Added schemes as a terminal-only concept, separate from the four UI themes
(the UI palette carries the whole QSS token set; terminal schemes are data).

- Source: WezTerm's `docs/colorschemes/data.json` (1001 schemes, no duplicate
  names, all with 8 normal + 8 bright entries). Compacted to name, author,
  16 ANSI colors, foreground, background, cursor: 285 KB instead of 890 KB,
  sorted by name, in `apps/desktop/resources/color-schemes.json`.
  Attribution: `resources/licenses/COLOR-SCHEMES.txt` (iTerm2-Color-Schemes
  MIT, Gogh MIT/Apache-2.0, base16 MIT, plus WezTerm's collection), installed
  with the other licenses.
- `TerminalColors` gained `Scheme`; new `terminal_scheme` string in Rust core
  and the bridge patch; legacy INI and TOML both accept it.
- `terminal_schemes.h/.cpp`: lazy JSON parse into `QVector<TerminalScheme>`,
  `findTerminalScheme` by exact name.
- `TerminalColorSource { Standard, Theme, Scheme }` replaces the `bool
  themeColors` in `TerminalOptions`; `TerminalWidget::setColorSource(source,
  scheme)` builds the palette (standard xterm / UI palette / scheme) and
  pushes it through `scampi_terminal_set_palette`. Live UI theme switches only
  recolour when the source is `Theme`.
- `TerminalSchemeDialog`: filter box, 1001-row list with author tooltips,
  preview widget (scheme background, foreground sample line, 16 swatches).
  View > Terminale > Colori has Standard, Segui il tema, Schema colori…; the
  last entry becomes "Schema: <name>…" and is checked while a scheme is
  active; cancelling restores the previous check state.
- Verification: `cargo test` (7 settings-parity tests), clippy clean,
  `cmake --build` clean, `ctest` 25/25 (scheme registry sorted/valid, dialog
  preselects the stored scheme), `--smoke-test` with
  `terminal_colors = "scheme"` / `terminal_scheme = "Tokyo Night"` starts
  cleanly.

Not done: a generic importer/exporter (WezTerm/Alacritty/iTerm2). The file is
already the canonical shape proposed for the app; format adapters can be added
later without touching the UI.

## 2026-11-18 -- color schemes split per file

Replaced the single 285 KB `resources/color-schemes.json` with 1001
pretty-printed per-scheme files under `resources/color-schemes/`, one
`<slug>.json` each (ANSI array on one line, trailing newline, display name
unchanged). `scripts/split-color-schemes.py` regenerates them from WezTerm's
compact array, takes the input/output paths as arguments, deletes nothing and
documents provenance. Seven bundled names collide after slugging (`Dracula`
vs `Dracula+`, case-only Catppuccin pairs, `tokyonight-day` vs
`tokyonight_day` and storm); the script resolves these deterministically with
`-2` suffixes and reports them, since dropping either entry would shrink the
registry (a `--strict-slugs` flag fails on collisions instead).

`terminal_schemes.cpp` now enumerates `:/resources/color-schemes` with `QDir`
and parses each JSON, warning once per unreadable/invalid file with its path;
the sorted `QVector<TerminalScheme>` and the public API are unchanged.
Build integration: `file(GLOB CONFIGURE_DEPENDS ...)` plus
`qt_add_resources(... PREFIX "/resources/color-schemes" BASE ...)` on both
`scampi` and `scampi_ui_tests` (verified resource alias:
`:/resources/color-schemes/<file>.json`), so new scheme files reconfigure
automatically; `resources.qrc` now holds only icons and fonts.

Verification: `cmake --build build` produced no errors or warnings; UI tests
25/25 incl. `terminalSchemeRegistryLoads` (8 ms test, 0.043 s wall); gdb
inspection of the loaded registry shows exactly 1001 schemes.
