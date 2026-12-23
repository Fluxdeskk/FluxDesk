//! The screen of one remote terminal: what programs there wrote, kept as a
//! grid of cells with its history. The window asks for a snapshot to paint.
use alacritty_terminal::{
    Term,
    event::{Event, EventListener, WindowSize},
    grid::{Dimensions, Scroll},
    index::{Boundary, Column, Direction, Line, Point, Side},
    selection::{Selection, SelectionType},
    term::{
        Config, Osc52, TermMode,
        cell::Flags,
        color::Colors,
        point_to_viewport,
        search::{Match, RegexIter, RegexSearch},
        viewport_to_point,
    },
    vte::ansi::{Color, CursorShape, Processor, Rgb},
};
use std::{sync::Arc, time::Instant};

/// Reports from the terminal to its owner. Never call back into the screen.
pub trait Outlet: Send + Sync {
    fn reply(&self, bytes: Vec<u8>);
    fn title(&self, text: Option<String>);
    fn copy(&self, text: String);
    fn bell(&self);
    fn color(&self, index: usize) -> u32;
    fn window(&self) -> WindowSize;
}
#[derive(Clone)]
pub struct Proxy(Arc<dyn Outlet>);
impl EventListener for Proxy {
    fn send_event(&self, event: Event) {
        match event {
            Event::PtyWrite(text) => self.0.reply(text.into_bytes()),
            Event::Title(text) => self.0.title(Some(text)),
            Event::ResetTitle => self.0.title(None),
            Event::ClipboardStore(_, text) => self.0.copy(text),
            Event::Bell => self.0.bell(),
            Event::ColorRequest(index, format) => {
                let [_, r, g, b] = self.0.color(index).to_be_bytes();
                self.0.reply(format(Rgb { r, g, b }).into_bytes());
            }
            Event::TextAreaSizeRequest(format) => {
                self.0.reply(format(self.0.window()).into_bytes())
            }
            // The clipboard of this computer is never handed out.
            _ => {}
        }
    }
}

#[derive(Clone, Copy)]
struct Size {
    columns: usize,
    lines: usize,
}
impl Dimensions for Size {
    fn total_lines(&self) -> usize {
        self.lines
    }
    fn screen_lines(&self) -> usize {
        self.lines
    }
    fn columns(&self) -> usize {
        self.columns
    }
}

/// One character cell. Colors are 0x01000000 plus an index into the palette
/// or 0x02000000 plus RGB. The low half of `flags` holds alacritty's.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Cell {
    pub ch: u32,
    pub fg: u32,
    pub bg: u32,
    pub flags: u32,
}
pub const SELECTED: u32 = 1 << 16;
pub const FOUND: u32 = 1 << 17;
pub const LINKED: u32 = 1 << 18;
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Info {
    pub columns: u32,
    pub lines: u32,
    /// Both -1 while the cursor is hidden or scrolled away.
    pub cursor_column: i32,
    pub cursor_line: i32,
    /// 0 block, 1 underline, 2 bar.
    pub cursor_shape: u32,
    pub cursor_blinks: u32,
    /// alacritty's TermMode.
    pub mode: u32,
    pub offset: u32,
    pub history: u32,
    pub selected: u32,
}
/// Marks that sit on the character before them: the cell and the mark.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Mark {
    pub cell: u32,
    pub ch: u32,
}

pub const HISTORY: usize = 10_000;
const LINK: &str = r#"(https?://|ftp://|sftp://|ssh://|mailto:)[^\x00-\x1f\x7f-\x9f<>"\s{}^⟨⟩`\\]+"#;

pub struct Screen {
    term: Term<Proxy>,
    parser: Processor,
    size: Size,
    found: Option<Match>,
}
impl Screen {
    pub fn new(columns: u16, lines: u16, outlet: Arc<dyn Outlet>, clipboard: bool) -> Self {
        let size = Self::sane(columns, lines);
        let config = Config {
            scrolling_history: HISTORY,
            osc52: if clipboard {
                Osc52::OnlyCopy
            } else {
                Osc52::Disabled
            },
            ..Config::default()
        };
        Self {
            term: Term::new(config, &size, Proxy(outlet)),
            parser: Processor::new(),
            size,
            found: None,
        }
    }
    fn sane(columns: u16, lines: u16) -> Size {
        Size {
            columns: usize::from(columns).clamp(2, 1000),
            lines: usize::from(lines).clamp(1, 500),
        }
    }
    /// Whether programs may put text on the clipboard of this computer.
    pub fn share_clipboard(&mut self, on: bool) {
        self.term.set_options(Config {
            scrolling_history: HISTORY,
            osc52: if on { Osc52::OnlyCopy } else { Osc52::Disabled },
            ..Config::default()
        });
    }
    pub fn feed(&mut self, bytes: &[u8]) {
        self.found = None;
        self.parser.advance(&mut self.term, bytes);
        // Marks without end on one character would only fill the memory.
        let point = self.term.grid().cursor.point;
        for back in 0..2 {
            let at = Point::new(point.line, Column(point.column.0.saturating_sub(back)));
            let cell = &mut self.term.grid_mut()[at];
            if cell.zerowidth().is_some_and(|marks| marks.len() > 64) {
                cell.extra = None;
            }
        }
    }
    /// A program asked to hold drawing until its update is complete. It gets
    /// until then, and release() draws what arrived.
    pub fn held_until(&self) -> Option<Instant> {
        self.parser.sync_timeout().sync_timeout()
    }
    pub fn release(&mut self) {
        self.parser.stop_sync(&mut self.term);
    }
    pub fn resize(&mut self, columns: u16, lines: u16) {
        let size = Self::sane(columns, lines);
        if (size.columns, size.lines) == (self.size.columns, self.size.lines) {
            return;
        }
        self.size = size;
        self.found = None;
        self.term.resize(size);
    }
    /// Out of whatever a program left behind: the alternate screen, the mouse,
    /// line drawing letters, a hidden cursor, a scroll region. The text stays.
    pub fn reset(&mut self) {
        self.release();
        self.feed(b"\x1b[?1049l\x1b[!p\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1004l\x1b[?1006l\x1b[?2004l\x1b[?1l\x1b>\x1b(B\x0f\x1b[r\x1b[?25h\x1b[0m");
        // The scroll region reset moves the cursor home, so go below the text.
        self.feed(b"\x1b[999;1H\r\n");
        self.term.scroll_display(Scroll::Bottom);
    }
    /// Start afresh below what is there, for a new shell after a lost
    /// connection. Modes of the program that ran before must not linger.
    pub fn renew(&mut self, note: &str) {
        self.reset();
        self.feed(format!("\x1b[2m{note}\x1b[0m\r\n").as_bytes());
    }
    fn code(color: Color, colors: &Colors) -> u32 {
        let index = match color {
            Color::Spec(c) => return 0x0200_0000 | u32::from_be_bytes([0, c.r, c.g, c.b]),
            Color::Indexed(i) => usize::from(i),
            Color::Named(n) => n as usize,
        };
        match colors[index] {
            Some(c) => 0x0200_0000 | u32::from_be_bytes([0, c.r, c.g, c.b]),
            None => 0x0100_0000 | index as u32,
        }
    }
    pub fn snapshot(&self, cells: &mut Vec<Cell>, marks: &mut Vec<Mark>) -> Info {
        let content = self.term.renderable_content();
        let (columns, lines) = (self.size.columns, self.size.lines);
        cells.clear();
        marks.clear();
        cells.resize(columns * lines, Cell::default());
        let offset = content.display_offset;
        for item in content.display_iter {
            let Some(at) = point_to_viewport(offset, item.point) else {
                continue;
            };
            let index = at.line * columns + at.column.0;
            let Some(cell) = cells.get_mut(index) else {
                continue;
            };
            let mut flags = u32::from(item.flags.bits());
            if content.selection.is_some_and(|s| s.contains(item.point)) {
                flags |= SELECTED;
            }
            if self.found.as_ref().is_some_and(|m| m.contains(&item.point)) {
                flags |= FOUND;
            }
            if item.hyperlink().is_some() {
                flags |= LINKED;
            }
            *cell = Cell {
                ch: item.c as u32,
                fg: Self::code(item.fg, content.colors),
                bg: Self::code(item.bg, content.colors),
                flags,
            };
            for mark in item.zerowidth().unwrap_or_default() {
                marks.push(Mark {
                    cell: index as u32,
                    ch: *mark as u32,
                });
            }
        }
        let cursor = point_to_viewport(offset, content.cursor.point)
            .filter(|p| p.line < lines && content.cursor.shape != CursorShape::Hidden);
        Info {
            columns: columns as u32,
            lines: lines as u32,
            cursor_column: cursor.map_or(-1, |p| p.column.0 as i32),
            cursor_line: cursor.map_or(-1, |p| p.line as i32),
            cursor_shape: match content.cursor.shape {
                CursorShape::Underline => 1,
                CursorShape::Beam => 2,
                _ => 0,
            },
            cursor_blinks: u32::from(self.term.cursor_style().blinking),
            mode: content.mode.bits(),
            offset: offset as u32,
            history: self.term.grid().history_size() as u32,
            selected: u32::from(content.selection.is_some()),
        }
    }
    fn point(&self, line: i32, column: i32) -> Point {
        let line = line.clamp(0, self.size.lines as i32 - 1) as usize;
        let column = column.clamp(0, self.size.columns as i32 - 1) as usize;
        viewport_to_point(
            self.term.grid().display_offset(),
            Point::new(line, Column(column)),
        )
    }
    /// `kind`: 0 characters, 1 words, 2 lines, 3 a rectangle.
    pub fn select(&mut self, line: i32, column: i32, right: bool, kind: i32) {
        let at = self.point(line, column);
        let kind = match kind {
            1 => SelectionType::Semantic,
            2 => SelectionType::Lines,
            3 => SelectionType::Block,
            _ => SelectionType::Simple,
        };
        let side = if right { Side::Right } else { Side::Left };
        self.term.selection = Some(Selection::new(kind, at, side));
    }
    pub fn extend(&mut self, line: i32, column: i32, right: bool) {
        let at = self.point(line, column);
        if let Some(selection) = &mut self.term.selection {
            selection.update(at, if right { Side::Right } else { Side::Left });
        }
    }
    pub fn select_all(&mut self) {
        let (start, end) = self.bounds();
        let mut selection = Selection::new(SelectionType::Simple, start, Side::Left);
        selection.update(end, Side::Right);
        self.term.selection = Some(selection);
    }
    pub fn deselect(&mut self) {
        self.term.selection = None;
    }
    pub fn selection(&self) -> String {
        self.term.selection_to_string().unwrap_or_default()
    }
    fn bounds(&self) -> (Point, Point) {
        (
            Point::new(self.term.topmost_line(), Column(0)),
            Point::new(self.term.bottommost_line(), self.term.last_column()),
        )
    }
    pub fn text(&self) -> String {
        let (start, end) = self.bounds();
        self.term.bounds_to_string(start, end)
    }
    /// Lines towards the history when positive.
    pub fn scroll(&mut self, lines: i32) {
        self.term.scroll_display(Scroll::Delta(lines));
    }
    pub fn scroll_to(&mut self, offset: i32) {
        self.scroll(offset.max(0) - self.term.grid().display_offset() as i32);
    }
    pub fn clear_history(&mut self) {
        self.term.scroll_display(Scroll::Bottom);
        self.term.grid_mut().clear_history();
        self.found = None;
    }
    /// The next match of plain text, upwards or downwards, marked and shown.
    pub fn find(&mut self, text: &str, up: bool) -> bool {
        let mut pattern = String::new();
        for c in text.chars() {
            // Escaped, these two would mean the edge of a word.
            if c.is_ascii_punctuation() && !matches!(c, '<' | '>') {
                pattern.push('\\');
            }
            pattern.push(c);
        }
        let previous = self.found.take();
        let Some(mut search) = (!text.is_empty())
            .then(|| RegexSearch::new(&pattern).ok())
            .flatten()
        else {
            return false;
        };
        let (first, last) = self.bounds();
        let direction = if up { Direction::Left } else { Direction::Right };
        let origin = match (&previous, up) {
            (Some(m), true) => m.start().sub(&self.term, Boundary::None, 1),
            (Some(m), false) => m.end().add(&self.term, Boundary::None, 1),
            (None, true) => last,
            (None, false) => first,
        };
        let side = if up { Side::Right } else { Side::Left };
        self.found = self
            .term
            .search_next(&mut search, origin, direction, side, None);
        if let Some(found) = &self.found {
            let start = *found.start();
            self.term.scroll_to_point(start);
        }
        self.found.is_some()
    }
    pub fn link(&self, line: i32, column: i32) -> String {
        let at = self.point(line, column);
        if let Some(link) = self.term.grid()[at].hyperlink() {
            return link.uri().to_owned();
        }
        let Ok(mut pattern) = RegexSearch::new(LINK) else {
            return String::new();
        };
        let start = self.term.line_search_left(at);
        let end = self.term.line_search_right(at);
        // A line without end could span the whole history.
        let near = Line(at.line.0 - 100)..=Line(at.line.0 + 100);
        if !near.contains(&start.line) || !near.contains(&end.line) {
            return String::new();
        }
        RegexIter::new(start, end, Direction::Right, &self.term, &mut pattern)
            .find(|m| m.contains(&at))
            .map(|m| {
                let text = self.term.bounds_to_string(*m.start(), *m.end());
                let mut text = &text[..];
                loop {
                    // A bracket belongs to the text around the link unless it opens in it.
                    let closes = text.ends_with(')') && text.matches(')').count() > text.matches('(').count();
                    if !closes && !text.ends_with(['.', ',', ';', ':', '!', '?', '\'']) {
                        return text.to_owned();
                    }
                    text = &text[..text.len() - 1];
                }
            })
            .unwrap_or_default()
    }
    #[cfg(test)]
    pub fn mode(&self) -> TermMode {
        *self.term.mode()
    }
}
// Qt reads these bits by value.
const _: () = {
    assert!(Flags::WIDE_CHAR.bits() == 1 << 5 && Flags::STRIKEOUT.bits() == 1 << 9);
    assert!(TermMode::APP_CURSOR.bits() == 2 && TermMode::ALT_SCREEN.bits() == 1 << 12);
    assert!(TermMode::BRACKETED_PASTE.bits() == 1 << 4 && TermMode::SGR_MOUSE.bits() == 1 << 5);
};

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;
    #[derive(Default)]
    struct Notes {
        replies: Mutex<Vec<u8>>,
        copied: Mutex<Vec<String>>,
        titles: Mutex<Vec<Option<String>>>,
    }
    impl Outlet for Notes {
        fn reply(&self, bytes: Vec<u8>) {
            self.replies.lock().unwrap().extend(bytes);
        }
        fn title(&self, text: Option<String>) {
            self.titles.lock().unwrap().push(text);
        }
        fn copy(&self, text: String) {
            self.copied.lock().unwrap().push(text);
        }
        fn bell(&self) {}
        fn color(&self, _: usize) -> u32 {
            0x0012_3456
        }
        fn window(&self) -> WindowSize {
            WindowSize {
                num_lines: 24,
                num_cols: 80,
                cell_width: 8,
                cell_height: 16,
            }
        }
    }
    fn screen(clipboard: bool) -> (Screen, Arc<Notes>) {
        let notes = Arc::new(Notes::default());
        (Screen::new(80, 24, notes.clone(), clipboard), notes)
    }
    fn row(screen: &Screen, line: usize) -> String {
        let (mut cells, mut marks) = (Vec::new(), Vec::new());
        let info = screen.snapshot(&mut cells, &mut marks);
        let columns = info.columns as usize;
        cells[line * columns..(line + 1) * columns]
            .iter()
            .filter_map(|c| char::from_u32(c.ch))
            .collect::<String>()
            .trim_end()
            .to_owned()
    }
    #[test]
    fn colors_cursor_and_replies() {
        let (mut s, notes) = screen(false);
        s.feed("\x1b]2;box\x07\x1b[31mred\x1b[38;2;1;2;3mrgb\x1b[0m e\u{301}\x1b[6n\x1b]11;?\x07".as_bytes());
        let (mut cells, mut marks) = (Vec::new(), Vec::new());
        let info = s.snapshot(&mut cells, &mut marks);
        assert_eq!(row(&s, 0), "redrgb e");
        assert_eq!((cells[0].fg, cells[3].fg), (0x0100_0001, 0x0201_0203));
        assert_eq!((info.cursor_column, info.cursor_line), (8, 0));
        assert_eq!((marks.len(), marks[0].cell, marks[0].ch), (1, 7, 0x301));
        let replies = String::from_utf8(notes.replies.lock().unwrap().clone()).unwrap();
        assert!(replies.contains("\x1b[1;9R"), "{replies:?}");
        assert!(replies.contains("rgb:1212/3434/5656"), "{replies:?}");
        assert_eq!(notes.titles.lock().unwrap()[0].as_deref(), Some("box"));
    }
    #[test]
    fn clipboard_only_when_allowed() {
        for allowed in [false, true] {
            let (mut s, notes) = screen(allowed);
            s.feed(b"\x1b]52;c;aGk=\x07\x1b]52;c;?\x07");
            assert_eq!(notes.copied.lock().unwrap().len(), usize::from(allowed));
            // Reading it never gets an answer.
            assert!(notes.replies.lock().unwrap().is_empty());
        }
    }
    #[test]
    fn selection_history_search_and_links() {
        let (mut s, _) = screen(false);
        for i in 0..100 {
            s.feed(format!("line {i}\r\n").as_bytes());
        }
        s.feed(b"see (https://example.org/a_(b)?q=1). done");
        assert_eq!(s.link(23, 10), "https://example.org/a_(b)?q=1");
        assert_eq!(s.link(23, 1), "");
        s.select(23, 0, false, 1);
        assert_eq!(s.selection(), "see");
        assert!(s.find("line 6", true));
        let (mut cells, mut marks) = (Vec::new(), Vec::new());
        let info = s.snapshot(&mut cells, &mut marks);
        let marked = |cells: &[Cell]| cells.iter().filter(|c| c.flags & FOUND != 0).count();
        assert!(info.offset > 0 && marked(&cells) == 6, "{} {}", info.offset, marked(&cells));
        assert!(!s.find("nowhere.*", true));
        s.feed(b"\r\n<a href=\"x\">\r\n");
        assert!(s.find("<a href=\"x\">", true));
        for _ in 0..1000 {
            s.feed("e\u{301}\u{302}".repeat(1).as_bytes());
            s.feed("\u{301}".repeat(100).as_bytes());
        }
        s.snapshot(&mut cells, &mut marks);
        assert!(marks.len() < 1000 * 80, "{}", marks.len());
        assert!(s.text().starts_with("line 0\n") && s.text().contains("line 99"));
        s.clear_history();
        assert!(!s.text().contains("line 6\n"));
    }
    #[test]
    fn a_new_shell_starts_without_old_modes() {
        let (mut s, _) = screen(false);
        s.feed(b"before\x1b[?1049h\x1b[?1000h\x1b[?1006h\x1b[?2004h\x1b[?1h\x1b[?25lfull screen");
        assert!(s.mode().contains(TermMode::ALT_SCREEN));
        s.renew("Reconnected");
        let left = TermMode::ALT_SCREEN
            | TermMode::MOUSE_MODE
            | TermMode::SGR_MOUSE
            | TermMode::BRACKETED_PASTE
            | TermMode::APP_CURSOR;
        assert!(!s.mode().intersects(left) && s.mode().contains(TermMode::SHOW_CURSOR));
        assert!(s.text().contains("before") && s.text().contains("Reconnected"));
    }
    #[test]
    fn hostile_output_and_sizes_do_not_panic() {
        let (mut s, _) = screen(true);
        let mut x = 0x2545_f491_4f6c_dd1d_u64;
        let mut bytes = Vec::new();
        for _ in 0..200_000 {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            // Mostly control sequences, with parameters far out of range.
            bytes.push(match x % 9 {
                0 => 0x1b,
                1 => b'[',
                2 => b';',
                3 => b'0' + (x >> 8) as u8 % 10,
                4 => b'@' + (x >> 8) as u8 % 60,
                5 => b'?',
                _ => (x >> 8) as u8,
            });
        }
        let (mut cells, mut marks) = (Vec::new(), Vec::new());
        for (i, chunk) in bytes.chunks(997).enumerate() {
            s.feed(chunk);
            if i % 7 == 0 {
                s.resize((i * 31 % 300) as u16, (i * 17 % 90) as u16);
            }
            s.select(i as i32 % 40 - 5, 900, true, i as i32 % 4);
            s.extend(-3, -9, false);
            let _ = (s.selection(), s.link(3, 3), s.find("a", i % 2 == 0));
            s.snapshot(&mut cells, &mut marks);
        }
    }
}
