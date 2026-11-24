//! Native terminal emulation built on `alacritty_terminal`.
//!
//! This crate owns the VT parser, grid, scrollback, alternate screen, cursor,
//! and terminal modes. It deliberately does not own a window, font renderer, or
//! SSH transport: the Qt widget paints [`TerminalFrame`] and `russh` supplies
//! the byte stream.

use std::sync::{Arc, Mutex, MutexGuard};

use alacritty_terminal::event::{Event, EventListener};
use alacritty_terminal::grid::Dimensions;
use alacritty_terminal::index::{Column, Line, Point};
use alacritty_terminal::term::cell::Flags;
use alacritty_terminal::term::{ClipboardType, Config, RenderableContent, Term, TermMode};
use alacritty_terminal::vte::ansi::{Color, CursorShape, NamedColor, Processor, Rgb};
use serde::{Deserialize, Serialize};

pub const ANSI_COLORS: usize = 16;
pub const HISTORY_LINES: usize = 10_000;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct TerminalSize {
    pub cols: usize,
    pub rows: usize,
}

impl TerminalSize {
    pub fn new(cols: usize, rows: usize) -> Self {
        Self {
            cols: cols.max(2),
            rows: rows.max(1),
        }
    }
}

impl Dimensions for TerminalSize {
    fn total_lines(&self) -> usize {
        self.rows
    }

    fn screen_lines(&self) -> usize {
        self.rows
    }

    fn columns(&self) -> usize {
        self.cols
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct TerminalPalette {
    pub ansi: [u32; ANSI_COLORS],
    pub foreground: u32,
    pub background: u32,
    pub cursor: u32,
}

impl TerminalPalette {
    /// Catppuccin Mocha, matching the Qt shell's terminal palette.
    pub fn mocha() -> Self {
        Self {
            ansi: [
                0x45475a, // black
                0xf38ba8, // red
                0xa6e3a1, // green
                0xf9e2af, // yellow
                0x89b4fa, // blue
                0xcba6f7, // magenta
                0x89dceb, // cyan
                0xcdd6f4, // white
                0x585b70, // bright black
                0xf38ba8, // bright red
                0xa6e3a1, // bright green
                0xf9e2af, // bright yellow
                0x89b4fa, // bright blue
                0xcba6f7, // bright magenta
                0x89dceb, // bright cyan
                0xcdd6f4, // bright white
            ],
            foreground: 0xcdd6f4,
            background: 0x11111b,
            cursor: 0xf5e0dc,
        }
    }

    /// Catppuccin Latte, used by the Qt shell in light mode.
    pub fn latte() -> Self {
        Self {
            ansi: [
                0x5c5f77, // black
                0xd20f39, // red
                0x40a02b, // green
                0xdf8e1d, // yellow
                0x1e66f5, // blue
                0x8839ef, // magenta
                0x179299, // cyan
                0xacb0be, // white
                0x6c6f85, // bright black
                0xd20f39, // bright red
                0x40a02b, // bright green
                0xdf8e1d, // bright yellow
                0x1e66f5, // bright blue
                0x8839ef, // bright magenta
                0x179299, // bright cyan
                0xbcc0cc, // bright white
            ],
            foreground: 0x4c4f69,
            background: 0xeff1f5,
            cursor: 0xdc8a78,
        }
    }

    /// Classic xterm colors, used when the terminal should not follow the UI
    /// theme.
    pub fn standard() -> Self {
        Self {
            ansi: [
                0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd, 0x00cdcd, 0xe5e5e5,
                0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00, 0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff,
            ],
            foreground: 0xe5e5e5,
            background: 0x000000,
            cursor: 0xffffff,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct TerminalCell {
    pub ch: char,
    pub fg: u32,
    pub bg: u32,
    pub flags: u16,
    pub wide: bool,
}

impl TerminalCell {
    fn blank(palette: &TerminalPalette) -> Self {
        Self {
            ch: ' ',
            fg: palette.foreground,
            bg: palette.background,
            flags: 0,
            wide: false,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TerminalFrame {
    pub cols: usize,
    pub rows: usize,
    pub history_size: usize,
    pub display_offset: usize,
    pub cursor_row: Option<usize>,
    pub cursor_col: usize,
    pub cursor_visible: bool,
    pub cursor_shape: u8,
    pub modes: u32,
    pub cells: Vec<TerminalCell>,
}

/// Text the remote asked to copy through OSC 52.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClipboardCopy {
    /// `true` targets the primary selection, `false` the clipboard.
    pub primary: bool,
    pub text: String,
}

#[derive(Debug, Default)]
struct PendingEvents {
    clipboard: Option<ClipboardCopy>,
    replies: String,
}

/// Collects the terminal events the UI must act on: OSC 52 copies and the
/// replies to remote queries (device attributes, cursor position, …).
#[derive(Debug, Clone, Default)]
struct TerminalEvents {
    pending: Arc<Mutex<PendingEvents>>,
}

impl TerminalEvents {
    fn lock(&self) -> MutexGuard<'_, PendingEvents> {
        self.pending
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
    }
}

impl EventListener for TerminalEvents {
    fn send_event(&self, event: Event) {
        match event {
            Event::ClipboardStore(kind, text) => {
                self.lock().clipboard = Some(ClipboardCopy {
                    primary: matches!(kind, ClipboardType::Selection),
                    text,
                });
            }
            Event::PtyWrite(text) => self.lock().replies.push_str(&text),
            _ => {}
        }
    }
}

pub struct TerminalSession {
    parser: Processor,
    term: Term<TerminalEvents>,
    events: TerminalEvents,
    size: TerminalSize,
    palette: TerminalPalette,
}

impl TerminalSession {
    pub fn new(cols: usize, rows: usize) -> Self {
        Self::with_palette(cols, rows, TerminalPalette::mocha())
    }

    pub fn with_palette(cols: usize, rows: usize, palette: TerminalPalette) -> Self {
        let size = TerminalSize::new(cols, rows);
        let config = Config {
            scrolling_history: HISTORY_LINES,
            ..Config::default()
        };
        let events = TerminalEvents::default();
        let term = Term::new(config, &size, events.clone());
        Self {
            parser: Processor::new(),
            term,
            events,
            size,
            palette,
        }
    }

    pub fn size(&self) -> TerminalSize {
        self.size
    }

    pub fn palette(&self) -> TerminalPalette {
        self.palette
    }

    /// Replace the fallback palette. Colors already overridden by the remote
    /// through OSC 4/10/11 stay in effect.
    pub fn set_palette(&mut self, palette: TerminalPalette) {
        self.palette = palette;
    }

    pub fn mode_bits(&self) -> u32 {
        self.term.mode().bits()
    }

    pub fn feed(&mut self, bytes: &[u8]) {
        self.parser.advance(&mut self.term, bytes);
    }

    /// The latest OSC 52 copy request since the last call, if any.
    pub fn take_clipboard(&self) -> Option<ClipboardCopy> {
        self.events.lock().clipboard.take()
    }

    /// Bytes the terminal must send back to the remote (answers to queries
    /// fed since the last call); empty when there are none.
    pub fn take_replies(&self) -> String {
        std::mem::take(&mut self.events.lock().replies)
    }

    pub fn resize(&mut self, cols: usize, rows: usize) {
        self.size = TerminalSize::new(cols, rows);
        self.term.resize(self.size);
    }

    /// Move the viewport: negative lines scroll back into history, positive
    /// towards the live screen (the same sign tmux copy-mode uses).
    pub fn scroll(&mut self, lines: i32) {
        let scroll = alacritty_terminal::grid::Scroll::Delta(lines.saturating_neg());
        self.term.scroll_display(scroll);
    }

    pub fn frame(&self) -> TerminalFrame {
        let RenderableContent {
            display_iter,
            cursor,
            display_offset,
            colors,
            mode,
            ..
        } = self.term.renderable_content();
        let mut cells = vec![TerminalCell::blank(&self.palette); self.size.cols * self.size.rows];
        for (index, item) in display_iter.enumerate() {
            if index >= cells.len() {
                break;
            }
            cells[index] = self.cell(item.cell, colors);
        }

        let cursor_row = usize::try_from(cursor.point.line.0 + display_offset as i32)
            .ok()
            .filter(|row| *row < self.size.rows);
        let cursor_col = cursor.point.column.0.min(self.size.cols.saturating_sub(1));
        let cursor_visible =
            cursor.shape != CursorShape::Hidden && mode.contains(TermMode::SHOW_CURSOR);

        TerminalFrame {
            cols: self.size.cols,
            rows: self.size.rows,
            history_size: self.term.grid().history_size(),
            display_offset,
            cursor_row,
            cursor_col,
            cursor_visible,
            cursor_shape: cursor_shape(cursor.shape),
            modes: mode.bits(),
            cells,
        }
    }

    /// Return selected text using absolute buffer rows.
    ///
    /// Row 0 is the oldest scrollback line; `history_size + visible_row` is
    /// the first row currently on screen. Rows and columns are inclusive.
    pub fn text_range(
        &self,
        start_row: usize,
        start_col: usize,
        end_row: usize,
        end_col: usize,
    ) -> String {
        let grid = self.term.grid();
        let history = grid.history_size();
        let last_row = history + self.size.rows.saturating_sub(1);
        let mut first_row = start_row.min(last_row);
        let mut last = end_row.min(last_row);
        let mut first_col = start_col.min(self.size.cols.saturating_sub(1));
        let mut last_col = end_col.min(self.size.cols.saturating_sub(1));
        if first_row > last || (first_row == last && first_col > last_col) {
            std::mem::swap(&mut first_row, &mut last);
            std::mem::swap(&mut first_col, &mut last_col);
        }

        let mut lines = Vec::with_capacity(last.saturating_sub(first_row) + 1);
        for row in first_row..=last {
            let line = Line(row as i32 - history as i32);
            let first = if row == first_row { first_col } else { 0 };
            let last_col_for_row = if row == last {
                last_col
            } else {
                self.size.cols.saturating_sub(1)
            };
            let mut text = String::new();
            for col in first..=last_col_for_row {
                let cell = &grid[Point::new(line, Column(col))];
                if cell
                    .flags
                    .intersects(Flags::WIDE_CHAR_SPACER | Flags::LEADING_WIDE_CHAR_SPACER)
                {
                    continue;
                }
                if cell.c != '\0' {
                    text.push(cell.c);
                }
            }
            while text.ends_with(' ') {
                text.pop();
            }
            lines.push(text);
        }
        lines.join("\n")
    }

    fn cell(
        &self,
        cell: &alacritty_terminal::term::cell::Cell,
        colors: &alacritty_terminal::term::color::Colors,
    ) -> TerminalCell {
        TerminalCell {
            ch: cell.c,
            fg: resolve_color(cell.fg, colors, &self.palette),
            bg: resolve_color(cell.bg, colors, &self.palette),
            flags: cell.flags.bits(),
            wide: cell.flags.contains(Flags::WIDE_CHAR),
        }
    }
}

fn cursor_shape(shape: CursorShape) -> u8 {
    match shape {
        CursorShape::Block => 0,
        CursorShape::Underline => 1,
        CursorShape::Beam => 2,
        CursorShape::HollowBlock => 3,
        CursorShape::Hidden => 4,
    }
}

fn resolve_color(
    color: Color,
    colors: &alacritty_terminal::term::color::Colors,
    palette: &TerminalPalette,
) -> u32 {
    match color {
        Color::Spec(rgb) => rgb_to_u32(rgb),
        Color::Named(named) => resolve_named(named, colors, palette),
        Color::Indexed(index) => {
            // OSC 4 can override every palette entry, including 16-255.
            if let Some(rgb) = colors[usize::from(index)] {
                return rgb_to_u32(rgb);
            }
            if index < ANSI_COLORS as u8 {
                resolve_named(named_from_index(index), colors, palette)
            } else {
                indexed_to_u32(index)
            }
        }
    }
}

fn resolve_named(
    named: NamedColor,
    colors: &alacritty_terminal::term::color::Colors,
    palette: &TerminalPalette,
) -> u32 {
    if let Some(rgb) = colors[named] {
        return rgb_to_u32(rgb);
    }
    match named {
        NamedColor::Black | NamedColor::DimBlack => palette.ansi[0],
        NamedColor::Red | NamedColor::DimRed => palette.ansi[1],
        NamedColor::Green | NamedColor::DimGreen => palette.ansi[2],
        NamedColor::Yellow | NamedColor::DimYellow => palette.ansi[3],
        NamedColor::Blue | NamedColor::DimBlue => palette.ansi[4],
        NamedColor::Magenta | NamedColor::DimMagenta => palette.ansi[5],
        NamedColor::Cyan | NamedColor::DimCyan => palette.ansi[6],
        NamedColor::White | NamedColor::DimWhite => palette.ansi[7],
        NamedColor::BrightBlack => palette.ansi[8],
        NamedColor::BrightRed => palette.ansi[9],
        NamedColor::BrightGreen => palette.ansi[10],
        NamedColor::BrightYellow => palette.ansi[11],
        NamedColor::BrightBlue => palette.ansi[12],
        NamedColor::BrightMagenta => palette.ansi[13],
        NamedColor::BrightCyan => palette.ansi[14],
        NamedColor::BrightWhite => palette.ansi[15],
        NamedColor::Foreground | NamedColor::BrightForeground | NamedColor::DimForeground => {
            palette.foreground
        }
        NamedColor::Background => palette.background,
        NamedColor::Cursor => palette.cursor,
    }
}

fn named_from_index(index: u8) -> NamedColor {
    match index {
        0 => NamedColor::Black,
        1 => NamedColor::Red,
        2 => NamedColor::Green,
        3 => NamedColor::Yellow,
        4 => NamedColor::Blue,
        5 => NamedColor::Magenta,
        6 => NamedColor::Cyan,
        7 => NamedColor::White,
        8 => NamedColor::BrightBlack,
        9 => NamedColor::BrightRed,
        10 => NamedColor::BrightGreen,
        11 => NamedColor::BrightYellow,
        12 => NamedColor::BrightBlue,
        13 => NamedColor::BrightMagenta,
        14 => NamedColor::BrightCyan,
        15 => NamedColor::BrightWhite,
        _ => NamedColor::Foreground,
    }
}

fn indexed_to_u32(index: u8) -> u32 {
    if index < 16 {
        return 0;
    }
    if index < 232 {
        let cube = index - 16;
        let r = cube / 36;
        let g = (cube % 36) / 6;
        let b = cube % 6;
        let scale = |value: u8| -> u32 {
            if value == 0 {
                0
            } else {
                55 + u32::from(value) * 40
            }
        };
        return (scale(r) << 16) | (scale(g) << 8) | scale(b);
    }
    let gray = 8 + u32::from(index - 232) * 10;
    (gray << 16) | (gray << 8) | gray
}

fn rgb_to_u32(rgb: Rgb) -> u32 {
    (u32::from(rgb.r) << 16) | (u32::from(rgb.g) << 8) | u32::from(rgb.b)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn text(frame: &TerminalFrame, row: usize, col: usize) -> char {
        frame.cells[row * frame.cols + col].ch
    }

    #[test]
    fn parses_text_into_the_visible_grid() {
        let mut session = TerminalSession::new(20, 4);
        session.feed(b"hello\r\nworld");
        let frame = session.frame();

        assert_eq!(frame.cols, 20);
        assert_eq!(frame.rows, 4);
        assert_eq!(text(&frame, 0, 0), 'h');
        assert_eq!(text(&frame, 0, 4), 'o');
        assert_eq!(text(&frame, 1, 0), 'w');
        assert_eq!(text(&frame, 1, 4), 'd');
        assert_eq!(frame.cursor_row, Some(1));
        assert_eq!(frame.cursor_col, 5);
    }

    #[test]
    fn applies_ansi_colors() {
        let mut session = TerminalSession::new(20, 4);
        session.feed(b"\x1b[31mred\x1b[0m normal");
        let frame = session.frame();
        let palette = TerminalPalette::mocha();

        assert_eq!(text(&frame, 0, 0), 'r');
        assert_eq!(frame.cells[0].fg, palette.ansi[1]);
        assert_eq!(frame.cells[4].fg, palette.foreground);
    }

    #[test]
    fn text_range_reads_scrollback() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"one\r\ntwo\r\nthree\r\nfour\r\nfive");
        assert_eq!(session.text_range(0, 0, 1, 3), "one\ntwo");
        assert_eq!(session.text_range(2, 0, 2, 5), "three");
    }

    #[test]
    fn negative_scroll_moves_into_history() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"one\r\ntwo\r\nthree\r\nfour\r\nfive");
        session.scroll(-2);
        assert_eq!(session.frame().display_offset, 2);
        session.scroll(-99);
        let top = session.frame();
        assert_eq!(top.display_offset, 3);
        assert_eq!(text(&top, 0, 0), 'o');
        session.scroll(99);
        assert_eq!(session.frame().display_offset, 0);
    }

    #[test]
    fn latte_palette_uses_light_background() {
        let palette = TerminalPalette::latte();
        assert_eq!(palette.background, 0xeff1f5);
        assert_eq!(palette.foreground, 0x4c4f69);
        assert_eq!(palette.ansi[1], 0xd20f39);
    }

    #[test]
    fn bright_named_colors_use_the_high_half() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"\x1b[1;31mA\x1b[1;91mB");
        let frame = session.frame();
        let palette = TerminalPalette::mocha();
        assert_eq!(frame.cells[0].fg, palette.ansi[1]);
        assert_eq!(frame.cells[1].fg, palette.ansi[9]);
    }

    #[test]
    fn osc_palette_overrides_indexed_colors() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"\x1b]4;200;#123456\x07\x1b[38;5;200mX");
        let frame = session.frame();
        assert_eq!(frame.cells[0].fg, 0x123456);
    }

    #[test]
    fn standard_palette_is_not_catppuccin() {
        let palette = TerminalPalette::standard();
        assert_eq!(palette.background, 0x000000);
        assert_eq!(palette.ansi[1], 0xcd0000);
    }

    #[test]
    fn set_palette_recolors_without_losing_osc_overrides() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"\x1b[31mR");
        assert_eq!(
            session.frame().cells[0].fg,
            TerminalPalette::mocha().ansi[1]
        );
        session.set_palette(TerminalPalette::standard());
        assert_eq!(
            session.frame().cells[0].fg,
            TerminalPalette::standard().ansi[1]
        );

        session.feed(b"\x1b]4;1;#123456\x07");
        session.set_palette(TerminalPalette::latte());
        assert_eq!(session.frame().cells[0].fg, 0x123456);
    }

    #[test]
    fn alternate_screen_and_resize_work() {
        let mut session = TerminalSession::new(20, 4);
        session.feed(b"main");
        session.feed(b"\x1b[?1049h\x1b[HALT");
        let alt = session.frame();
        assert_ne!(alt.modes & TermMode::ALT_SCREEN.bits(), 0);
        assert_eq!(text(&alt, 0, 0), 'A');

        session.feed(b"\x1b[?1049l");
        assert_eq!(text(&session.frame(), 0, 0), 'm');

        session.resize(40, 10);
        let resized = session.frame();
        assert_eq!(resized.cols, 40);
        assert_eq!(resized.rows, 10);
        assert_eq!(resized.cells.len(), 400);
    }

    #[test]
    fn osc52_copy_reaches_the_clipboard_once() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"\x1b]52;c;aGVsbG8=\x07");
        assert_eq!(
            session.take_clipboard(),
            Some(ClipboardCopy {
                primary: false,
                text: "hello".to_owned()
            })
        );
        assert_eq!(session.take_clipboard(), None);

        // tmux sends an empty selection parameter: it means the clipboard.
        session.feed(b"\x1b]52;;d29ybGQ=\x07");
        assert_eq!(
            session.take_clipboard(),
            Some(ClipboardCopy {
                primary: false,
                text: "world".to_owned()
            })
        );
        session.feed(b"\x1b]52;p;cHJpbWFyeQ==\x07");
        assert_eq!(
            session.take_clipboard(),
            Some(ClipboardCopy {
                primary: true,
                text: "primary".to_owned()
            })
        );
    }

    #[test]
    fn osc52_paste_requests_are_ignored() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"\x1b]52;c;?\x07");
        assert_eq!(session.take_clipboard(), None);
        assert_eq!(session.take_replies(), "");
    }

    #[test]
    fn queries_produce_replies_for_the_remote() {
        let mut session = TerminalSession::new(10, 2);
        session.feed(b"ab\x1b[6n");
        assert_eq!(session.take_replies(), "\x1b[1;3R");
        assert_eq!(session.take_replies(), "");
    }
}
