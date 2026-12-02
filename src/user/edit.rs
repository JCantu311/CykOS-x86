//! EDIT - the CykOS vi-style text editor.
//!
//! The document is one flat byte buffer (lines separated by '\n') plus a line
//! start index that is rebuilt after every edit. Lines have no length limit and
//! scroll horizontally. Every edit goes through `insert`/`delete`, which enforce
//! capacity limits and record the change in the undo log.
//!
//! Normal mode:  h j k l / arrows, 0 ^ $ Home End, w b, gg G, PgUp PgDn,
//!               i I a A o O, x X D J r<c>, dd yy p P, >> <<, u, / n, :
//! Insert mode:  Esc leaves; Enter auto-indents; Tab inserts a soft tab;
//!               Backspace removes one soft-tab level inside leading spaces.
//! Commands:     :w [name]  :w!  :q  :q!  :wq  :x  :e!  :<line>
//!               :set ai|noai et|noet nu|nonu   :syntax on|off   :help
//! Ctrl+L redraws the whole screen in any mode.

#![no_std]
#![no_main]
#![allow(static_mut_refs)]
#![allow(dead_code)]

use core::panic::PanicInfo;
use core::ptr::{addr_of_mut, copy, copy_nonoverlapping, read_unaligned, write_unaligned};

#[path = "syscall.rs"]
mod syscall;
use syscall::{clear_screen, exit, get_char, set_cursor as sys_set_cursor,
              vfs_read_file_by_name, vfs_write_file, write_text_cell};

// =========================================================================
// Configuration
// =========================================================================
const SCREEN_COLS: usize = 80;
const SCREEN_ROWS: usize = 25;
const TEXT_ROWS: usize = 24;
const STATUS_ROW: usize = 24;

// Static applications live in a 576 KiB arena, so all buffers are sized to
// fit inside it together with the code.
const TEXT_CAP: usize = 128 * 1024;
const MAX_LINES: usize = 16 * 1024;
// CRLF output adds at most one byte per line break plus the final "\r\n".
const SAVE_CAP: usize = TEXT_CAP + MAX_LINES + 2;
const UNDO_CAP: usize = 32 * 1024;
const YANK_CAP: usize = 16 * 1024;

const TAB_STOP: usize = 8;      // display width of a literal tab
const INDENT_WIDTH: usize = 4;  // one auto-indent / soft-tab level
const MAX_INDENT: usize = 256;  // longest indent copied by auto-indent

const NAME_CAP: usize = 128;    // kernel path limit, including the NUL
const CMD_CAP: usize = 64;
const MSG_CAP: usize = 80;
const SEARCH_CAP: usize = 64;

// Key codes delivered by the CykOS keyboard driver.
const KEY_UP: u8       = 0x80;
const KEY_DOWN: u8     = 0x81;
const KEY_LEFT: u8     = 0x82;
const KEY_RIGHT: u8    = 0x83;
const KEY_HOME: u8     = 0x84;
const KEY_END: u8      = 0x85;
const KEY_PAGEUP: u8   = 0x86;
const KEY_PAGEDOWN: u8 = 0x87;
const KEY_INSERT: u8   = 0x88;
const KEY_DELETE: u8   = 0x89;
const KEY_BACKSPACE: u8 = 0x08;
const KEY_TAB: u8      = 0x09;
const KEY_CTRL_L: u8   = 0x0C;
const KEY_ESC: u8      = 0x1B;

// VGA text attributes (foreground | background << 4).
const A_TEXT: u8 = 0x07;
const A_KEYWORD: u8 = 0x0E;
const A_TYPE: u8 = 0x0A;
const A_STRING: u8 = 0x0C;
const A_NUMBER: u8 = 0x0D;
const A_COMMENT: u8 = 0x03;
const A_PREPROC: u8 = 0x09;
const A_CTRL: u8 = 0x70;
const A_TILDE: u8 = 0x09;
const A_GUTTER: u8 = 0x08;
const A_STATUS: u8 = 0x70;
const A_ERROR: u8 = 0x4F;
const A_MODE_NORMAL: u8 = 0x1F;
const A_MODE_INSERT: u8 = 0x2F;
const A_CMDLINE: u8 = 0x0F;

// Undo record layout: data bytes followed by a fixed header, so the log can
// be popped from its end.
const UNDO_HDR: usize = 10; // pos u32, len u32, kind u8, group-start u8
const U_INS: u8 = 1;
const U_DEL: u8 = 2;

#[derive(Copy, Clone, PartialEq)]
enum Mode {
    Normal,
    Insert,
    Command,
}

#[derive(Copy, Clone, PartialEq)]
enum Lang {
    Plain,
    C,
    Rust,
    Lua,
    Shell,
    Make,
}

// =========================================================================
// Storage (all zero-initialised, so it lives in .bss)
// =========================================================================
static mut TEXT: [u8; TEXT_CAP + 1] = [0; TEXT_CAP + 1]; // +1 detects oversized files
static mut LINE_START: [u32; MAX_LINES] = [0; MAX_LINES];
static mut SAVE_BUF: [u8; SAVE_CAP] = [0; SAVE_CAP];
static mut UNDO_BUF: [u8; UNDO_CAP] = [0; UNDO_CAP];
static mut YANK_BUF: [u8; YANK_CAP] = [0; YANK_CAP];
// Last cell written to each screen position; 0 means "unknown, redraw".
static mut SHADOW: [u16; SCREEN_COLS * SCREEN_ROWS] = [0; SCREEN_COLS * SCREEN_ROWS];

#[inline(always)]
fn tp() -> *mut u8 { addr_of_mut!(TEXT) as *mut u8 }
#[inline(always)]
fn tget(i: usize) -> u8 { unsafe { *tp().add(i) } }
#[inline(always)]
fn lsp() -> *mut u32 { addr_of_mut!(LINE_START) as *mut u32 }
#[inline(always)]
fn up() -> *mut u8 { addr_of_mut!(UNDO_BUF) as *mut u8 }
#[inline(always)]
fn yp() -> *mut u8 { addr_of_mut!(YANK_BUF) as *mut u8 }
#[inline(always)]
fn sp() -> *mut u8 { addr_of_mut!(SAVE_BUF) as *mut u8 }

// =========================================================================
// Small helpers (written by hand to stay free of libcore panics)
// =========================================================================
#[inline(always)]
fn min(a: usize, b: usize) -> usize { if a < b { a } else { b } }
#[inline(always)]
fn is_blank(b: u8) -> bool { b == b' ' || b == b'\t' }
#[inline(always)]
fn is_digit(b: u8) -> bool { b >= b'0' && b <= b'9' }
#[inline(always)]
fn is_ident_start(b: u8) -> bool { (b >= b'a' && b <= b'z') || (b >= b'A' && b <= b'Z') || b == b'_' }
#[inline(always)]
fn is_ident(b: u8) -> bool { is_ident_start(b) || is_digit(b) }
#[inline(always)]
fn lower(b: u8) -> u8 { if b >= b'A' && b <= b'Z' { b + 32 } else { b } }

fn bytes_eq(a: *const u8, b: *const u8, n: usize) -> bool {
    for i in 0..n {
        if unsafe { *a.add(i) != *b.add(i) } { return false; }
    }
    true
}

fn slice_eq(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && bytes_eq(a.as_ptr(), b.as_ptr(), a.len())
}

fn slice_eq_ci(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false; }
    let mut i = 0;
    for &x in a {
        if lower(x) != lower(unsafe { *b.as_ptr().add(i) }) { return false; }
        i += 1;
    }
    true
}

fn sub(s: &[u8], from: usize, to: usize) -> &[u8] {
    let to = min(to, s.len());
    let from = min(from, to);
    unsafe { core::slice::from_raw_parts(s.as_ptr().add(from), to - from) }
}

fn trim(s: &[u8]) -> &[u8] {
    let mut a = 0;
    let mut b = s.len();
    while a < b && is_blank(unsafe { *s.as_ptr().add(a) }) { a += 1; }
    while b > a && is_blank(unsafe { *s.as_ptr().add(b - 1) }) { b -= 1; }
    sub(s, a, b)
}

/// Writes `v` in decimal into `out`, returning the number of digits.
fn fmt_num(mut v: usize, out: &mut [u8; 12]) -> usize {
    let mut tmp = [0u8; 12];
    let mut n = 0;
    while n < 12 {
        tmp[n] = b'0' + (v % 10) as u8;
        n += 1;
        v /= 10;
        if v == 0 { break; }
    }
    for i in 0..n {
        out[i] = tmp[n - 1 - i];
    }
    n
}

fn digits(v: usize) -> usize {
    let mut buf = [0u8; 12];
    fmt_num(v, &mut buf)
}

// =========================================================================
// Screen output
// =========================================================================
fn draw(x: usize, y: usize, ch: u8, attr: u8) {
    if x >= SCREEN_COLS || y >= SCREEN_ROWS { return; }
    let cell = ((attr as u16) << 8) | ch as u16;
    unsafe {
        let slot = (addr_of_mut!(SHADOW) as *mut u16).add(y * SCREEN_COLS + x);
        if *slot != cell {
            *slot = cell;
            let _ = write_text_cell(x as u32, y as u32, ch, attr);
        }
    }
}

fn invalidate_screen() {
    unsafe {
        let s = addr_of_mut!(SHADOW) as *mut u16;
        for i in 0..SCREEN_COLS * SCREEN_ROWS { *s.add(i) = 0; }
    }
}

fn place_cursor(col: usize, row: usize) {
    let _ = unsafe { sys_set_cursor(col as u32, row as u32) };
}

// =========================================================================
// Syntax highlighting
// =========================================================================
struct LangDef {
    line_comment: &'static [u8],
    block_open: &'static [u8],
    block_close: &'static [u8],
    preproc: bool,            // '#' at line start starts a directive (C)
    char_literals: bool,      // 'x' is a character literal (C, Rust)
    single_quote_strings: bool,
    braces: bool,             // '{' / '}' drive smart indentation
    keywords: &'static [&'static [u8]],
    types: &'static [&'static [u8]],
}

static C_KEYWORDS: &[&[u8]] = &[
    b"auto", b"break", b"case", b"const", b"continue", b"default", b"do", b"else",
    b"enum", b"extern", b"for", b"goto", b"if", b"inline", b"register", b"restrict",
    b"return", b"sizeof", b"static", b"struct", b"switch", b"typedef", b"union",
    b"volatile", b"while", b"asm", b"__asm__", b"__attribute__", b"NULL", b"true",
    b"false",
];
static C_TYPES: &[&[u8]] = &[
    b"void", b"char", b"short", b"int", b"long", b"float", b"double", b"signed",
    b"unsigned", b"_Bool", b"bool", b"size_t", b"ssize_t", b"off_t", b"FILE",
    b"int8_t", b"int16_t", b"int32_t", b"int64_t", b"uint8_t", b"uint16_t",
    b"uint32_t", b"uint64_t", b"intptr_t", b"uintptr_t",
];
static RUST_KEYWORDS: &[&[u8]] = &[
    b"as", b"async", b"await", b"break", b"const", b"continue", b"crate", b"dyn",
    b"else", b"enum", b"extern", b"false", b"fn", b"for", b"if", b"impl", b"in",
    b"let", b"loop", b"match", b"mod", b"move", b"mut", b"pub", b"ref", b"return",
    b"self", b"Self", b"static", b"struct", b"super", b"trait", b"true", b"type",
    b"unsafe", b"use", b"where", b"while",
];
static RUST_TYPES: &[&[u8]] = &[
    b"u8", b"u16", b"u32", b"u64", b"u128", b"usize", b"i8", b"i16", b"i32", b"i64",
    b"i128", b"isize", b"f32", b"f64", b"bool", b"char", b"str", b"String", b"Vec",
    b"Option", b"Result", b"Some", b"None", b"Ok", b"Err", b"Box",
];
static LUA_KEYWORDS: &[&[u8]] = &[
    b"and", b"break", b"do", b"else", b"elseif", b"end", b"false", b"for",
    b"function", b"goto", b"if", b"in", b"local", b"nil", b"not", b"or", b"repeat",
    b"return", b"then", b"true", b"until", b"while",
];
static SHELL_KEYWORDS: &[&[u8]] = &[
    b"if", b"then", b"else", b"elif", b"fi", b"for", b"while", b"do", b"done",
    b"case", b"esac", b"in", b"function", b"return", b"exit", b"echo", b"cd",
];
static NO_WORDS: &[&[u8]] = &[];

static C_DEF: LangDef = LangDef {
    line_comment: b"//", block_open: b"/*", block_close: b"*/", preproc: true,
    char_literals: true, single_quote_strings: false, braces: true,
    keywords: C_KEYWORDS, types: C_TYPES,
};
static RUST_DEF: LangDef = LangDef {
    line_comment: b"//", block_open: b"/*", block_close: b"*/", preproc: false,
    char_literals: true, single_quote_strings: false, braces: true,
    keywords: RUST_KEYWORDS, types: RUST_TYPES,
};
static LUA_DEF: LangDef = LangDef {
    line_comment: b"--", block_open: b"--[[", block_close: b"]]", preproc: false,
    char_literals: false, single_quote_strings: true, braces: false,
    keywords: LUA_KEYWORDS, types: NO_WORDS,
};
static SHELL_DEF: LangDef = LangDef {
    line_comment: b"#", block_open: b"", block_close: b"", preproc: false,
    char_literals: false, single_quote_strings: true, braces: false,
    keywords: SHELL_KEYWORDS, types: NO_WORDS,
};
static MAKE_DEF: LangDef = LangDef {
    line_comment: b"#", block_open: b"", block_close: b"", preproc: false,
    char_literals: false, single_quote_strings: false, braces: false,
    keywords: NO_WORDS, types: NO_WORDS,
};

fn lang_def(lang: Lang) -> Option<&'static LangDef> {
    match lang {
        Lang::C => Some(&C_DEF),
        Lang::Rust => Some(&RUST_DEF),
        Lang::Lua => Some(&LUA_DEF),
        Lang::Shell => Some(&SHELL_DEF),
        Lang::Make => Some(&MAKE_DEF),
        Lang::Plain => None,
    }
}

#[inline(always)]
fn at(p: *const u8, i: usize) -> u8 { unsafe { *p.add(i) } }

fn starts_with(p: *const u8, len: usize, i: usize, pat: &[u8]) -> bool {
    !pat.is_empty() && i <= len && pat.len() <= len - i &&
        bytes_eq(unsafe { p.add(i) }, pat.as_ptr(), pat.len())
}

fn find(p: *const u8, len: usize, from: usize, pat: &[u8]) -> Option<usize> {
    let mut i = from;
    while i < len {
        if starts_with(p, len, i, pat) { return Some(i); }
        i += 1;
    }
    None
}

fn in_list(p: *const u8, n: usize, list: &[&[u8]]) -> bool {
    for w in list {
        if w.len() == n && bytes_eq(p, w.as_ptr(), n) { return true; }
    }
    false
}

/// Classifies the token starting at `i` in the line `p[0..len]`. Returns the
/// token end and its attribute. `in_block` carries block-comment state across
/// lines; `first_nb` is the index of the line's first non-blank byte.
fn token(p: *const u8, len: usize, i: usize, first_nb: usize, d: &LangDef,
         in_block: &mut bool) -> (usize, u8) {
    if *in_block {
        return match find(p, len, i, d.block_close) {
            Some(k) => { *in_block = false; (k + d.block_close.len(), A_COMMENT) }
            None => (len, A_COMMENT),
        };
    }
    let c = at(p, i);
    if starts_with(p, len, i, d.block_open) {
        *in_block = true;
        return match find(p, len, i + d.block_open.len(), d.block_close) {
            Some(k) => { *in_block = false; (k + d.block_close.len(), A_COMMENT) }
            None => (len, A_COMMENT),
        };
    }
    if starts_with(p, len, i, d.line_comment) {
        return (len, A_COMMENT);
    }
    if d.preproc && c == b'#' && i == first_nb {
        let mut j = i + 1;
        while j < len && !starts_with(p, len, j, b"//") && !starts_with(p, len, j, b"/*") {
            j += 1;
        }
        return (j, A_PREPROC);
    }
    if c == b'"' || (c == b'\'' && d.single_quote_strings) {
        let mut j = i + 1;
        while j < len {
            let b = at(p, j);
            if b == b'\\' { j += 2; continue; }
            j += 1;
            if b == c { break; }
        }
        return (min(j, len), A_STRING);
    }
    if c == b'\'' && d.char_literals {
        // 'x' or '\n'-style literals; anything else (Rust lifetimes) is plain.
        if i + 1 < len && at(p, i + 1) == b'\\' {
            let mut j = i + 2;
            while j < len && j < i + 12 {
                if at(p, j) == b'\'' { return (j + 1, A_STRING); }
                j += 1;
            }
        } else if i + 2 < len && at(p, i + 2) == b'\'' {
            return (i + 3, A_STRING);
        }
        return (i + 1, A_TEXT);
    }
    if is_digit(c) {
        let mut j = i + 1;
        while j < len && (is_ident(at(p, j)) || at(p, j) == b'.') { j += 1; }
        return (j, A_NUMBER);
    }
    if is_ident_start(c) {
        let mut j = i + 1;
        while j < len && is_ident(at(p, j)) { j += 1; }
        let w = unsafe { p.add(i) };
        let attr = if in_list(w, j - i, d.keywords) {
            A_KEYWORD
        } else if in_list(w, j - i, d.types) {
            A_TYPE
        } else {
            A_TEXT
        };
        return (j, attr);
    }
    (i + 1, A_TEXT)
}

// =========================================================================
// Editor state
// =========================================================================
struct Ed {
    len: usize,
    lines: usize,
    row: usize,
    col: usize,          // byte offset within the line
    want_vcol: usize,    // display column kept across vertical moves
    top: usize,
    left: usize,
    mode: Mode,
    pending: u8,         // first key of a two-key command (dd, yy, gg, >>, <<, r)
    dirty: bool,
    truncated: bool,     // the file did not fit when loaded
    crlf: bool,
    autoindent: bool,
    expandtab: bool,
    syntax: bool,
    number: bool,
    lang: Lang,
    name: [u8; NAME_CAP],
    name_len: usize,
    cmd: [u8; CMD_CAP],
    cmd_len: usize,
    cmd_prefix: u8,
    msg: [u8; MSG_CAP],
    msg_len: usize,
    msg_err: bool,
    search: [u8; SEARCH_CAP],
    search_len: usize,
    yank_len: usize,
    yank_valid: bool,
    undo_len: usize,
    undo_new_group: bool,
    undo_replaying: bool,
    clean_mark: usize,   // undo_len at the last load/save
    clean_valid: bool,
}

static mut ED: Ed = Ed {
    len: 0, lines: 1, row: 0, col: 0, want_vcol: 0, top: 0, left: 0,
    mode: Mode::Normal, pending: 0, dirty: false, truncated: false, crlf: false,
    autoindent: true, expandtab: true, syntax: true, number: false, lang: Lang::Plain,
    name: [0; NAME_CAP], name_len: 0, cmd: [0; CMD_CAP], cmd_len: 0, cmd_prefix: b':',
    msg: [0; MSG_CAP], msg_len: 0, msg_err: false, search: [0; SEARCH_CAP],
    search_len: 0, yank_len: 0, yank_valid: false, undo_len: 0,
    undo_new_group: true, undo_replaying: false, clean_mark: 0, clean_valid: true,
};

// =========================================================================
// Application entry point (must stay in the .entry section)
// =========================================================================
#[no_mangle]
#[link_section = ".entry"]
pub extern "C" fn main(argc: isize, argv: *const *const u8) -> i32 {
    let e = unsafe { &mut *addr_of_mut!(ED) };
    let mut n = 0;
    if argc > 1 && !argv.is_null() {
        let arg = unsafe { *argv.add(1) };
        if !arg.is_null() {
            while n < NAME_CAP - 1 {
                let b = unsafe { *arg.add(n) };
                if b == 0 { break; }
                e.name[n] = b;
                n += 1;
            }
        }
    }
    if n == 0 {
        for &b in b"UNTITLED.TXT" {
            if n < NAME_CAP - 1 { e.name[n] = b; n += 1; }
        }
    }
    if n < NAME_CAP { e.name[n] = 0; }
    e.name_len = n;
    e.detect_lang();
    e.load();
    e.run()
}

// Dual entry point compatibility
#[no_mangle]
pub extern "C" fn user_edit(argc: isize, argv: *const *const u8) -> i32 {
    main(argc, argv)
}

impl Ed {
    // ---------------------------------------------------------------------
    // Messages
    // ---------------------------------------------------------------------
    fn msg_clear(&mut self) { self.msg_len = 0; self.msg_err = false; }

    fn msg_push(&mut self, s: &[u8]) {
        for &b in s {
            if self.msg_len < MSG_CAP { self.msg[self.msg_len] = b; self.msg_len += 1; }
        }
    }

    fn msg_num(&mut self, v: usize) {
        let mut buf = [0u8; 12];
        let n = fmt_num(v, &mut buf);
        self.msg_push(sub(&buf, 0, n));
    }

    fn info(&mut self, s: &[u8]) { self.msg_clear(); self.msg_push(s); }

    fn error(&mut self, s: &[u8]) { self.msg_clear(); self.msg_push(s); self.msg_err = true; }

    // ---------------------------------------------------------------------
    // Line index and cursor geometry
    // ---------------------------------------------------------------------
    fn line_start(&self, r: usize) -> usize {
        if r < self.lines && r < MAX_LINES { unsafe { *lsp().add(r) as usize } } else { self.len }
    }

    fn line_end(&self, r: usize) -> usize {
        if r + 1 < self.lines { self.line_start(r + 1) - 1 } else { self.len }
    }

    fn line_len(&self, r: usize) -> usize { self.line_end(r) - self.line_start(r) }

    /// Number of leading blank bytes on line `r`.
    fn indent_len(&self, r: usize) -> usize {
        let s = self.line_start(r);
        let l = self.line_len(r);
        let mut i = 0;
        while i < l && is_blank(tget(s + i)) { i += 1; }
        i
    }

    fn rebuild_lines(&mut self) {
        let p = lsp();
        unsafe { *p = 0; }
        let mut n = 1;
        for i in 0..self.len {
            if tget(i) == b'\n' && n < MAX_LINES {
                unsafe { *p.add(n) = (i + 1) as u32; }
                n += 1;
            }
        }
        self.lines = n;
    }

    fn row_of(&self, pos: usize) -> usize {
        let mut lo = 0;
        let mut hi = self.lines - 1;
        while lo < hi {
            let mid = (lo + hi + 1) / 2;
            if self.line_start(mid) <= pos { lo = mid; } else { hi = mid - 1; }
        }
        lo
    }

    fn cursor_pos(&self) -> usize { self.line_start(self.row) + self.col }

    fn set_pos(&mut self, pos: usize) {
        let p = min(pos, self.len);
        self.row = self.row_of(p);
        self.col = p - self.line_start(self.row);
    }

    fn clamp(&mut self) {
        if self.lines == 0 { self.lines = 1; }
        if self.row >= self.lines { self.row = self.lines - 1; }
        let l = self.line_len(self.row);
        let max = if self.mode == Mode::Insert { l } else if l > 0 { l - 1 } else { 0 };
        if self.col > max { self.col = max; }
    }

    fn vcol_of(&self, r: usize, col: usize) -> usize {
        let s = self.line_start(r);
        let end = min(col, self.line_len(r));
        let mut v = 0;
        for i in 0..end {
            v = if tget(s + i) == b'\t' { (v / TAB_STOP + 1) * TAB_STOP } else { v + 1 };
        }
        v
    }

    fn col_for_vcol(&self, r: usize, target: usize) -> usize {
        let s = self.line_start(r);
        let l = self.line_len(r);
        let mut v = 0;
        let mut c = 0;
        while c < l {
            let next = if tget(s + c) == b'\t' { (v / TAB_STOP + 1) * TAB_STOP } else { v + 1 };
            if next > target { break; }
            v = next;
            c += 1;
        }
        c
    }

    fn move_vertical(&mut self, down: bool, count: usize) {
        if down {
            self.row = min(self.row + count, self.lines - 1);
        } else {
            self.row = if self.row > count { self.row - count } else { 0 };
        }
        self.col = self.col_for_vcol(self.row, self.want_vcol);
    }

    fn braces(&self) -> bool {
        match lang_def(self.lang) { Some(d) => d.braces, None => false }
    }

    // ---------------------------------------------------------------------
    // Editing primitives
    // ---------------------------------------------------------------------
    fn raw_insert(&mut self, at_pos: usize, src: *const u8, n: usize) {
        unsafe {
            copy(tp().add(at_pos), tp().add(at_pos + n), self.len - at_pos);
            copy_nonoverlapping(src, tp().add(at_pos), n);
        }
        self.len += n;
    }

    fn raw_delete(&mut self, at_pos: usize, n: usize) {
        unsafe { copy(tp().add(at_pos + n), tp().add(at_pos), self.len - at_pos - n); }
        self.len -= n;
    }

    fn can_insert(&mut self, n: usize, newlines: usize) -> bool {
        if n > TEXT_CAP - self.len {
            self.error(b"Buffer full (128 KiB limit)");
            return false;
        }
        if newlines > MAX_LINES - self.lines {
            self.error(b"Too many lines (16384 limit)");
            return false;
        }
        true
    }

    /// Inserts `n` bytes from `src` (which must not point into the text).
    fn insert(&mut self, at_pos: usize, src: *const u8, n: usize) -> bool {
        if n == 0 { return true; }
        if at_pos > self.len { return false; }
        let mut newlines = 0;
        for i in 0..n {
            if unsafe { *src.add(i) } == b'\n' { newlines += 1; }
        }
        if !self.can_insert(n, newlines) { return false; }
        self.log(U_INS, at_pos, src, n);
        self.raw_insert(at_pos, src, n);
        self.dirty = true;
        self.rebuild_lines();
        true
    }

    fn insert_bytes(&mut self, at_pos: usize, s: &[u8]) -> bool {
        self.insert(at_pos, s.as_ptr(), s.len())
    }

    fn delete(&mut self, at_pos: usize, n: usize) {
        if at_pos >= self.len { return; }
        let n = min(n, self.len - at_pos);
        if n == 0 { return; }
        self.log(U_DEL, at_pos, unsafe { tp().add(at_pos) }, n);
        self.raw_delete(at_pos, n);
        self.dirty = true;
        self.rebuild_lines();
    }

    // ---------------------------------------------------------------------
    // Undo log
    // ---------------------------------------------------------------------
    fn begin_group(&mut self) { self.undo_new_group = true; }

    fn undo_read(end: usize) -> (usize, usize, u8, bool) {
        unsafe {
            let h = up().add(end - UNDO_HDR);
            let pos = read_unaligned(h as *const u32) as usize;
            let n = read_unaligned(h.add(4) as *const u32) as usize;
            (pos, n, *h.add(8), *h.add(9) != 0)
        }
    }

    fn undo_write(at_off: usize, pos: usize, n: usize, kind: u8, group: bool) {
        unsafe {
            let h = up().add(at_off);
            write_unaligned(h as *mut u32, pos as u32);
            write_unaligned(h.add(4) as *mut u32, n as u32);
            *h.add(8) = kind;
            *h.add(9) = group as u8;
        }
    }

    fn log(&mut self, kind: u8, at_pos: usize, src: *const u8, n: usize) {
        if self.undo_replaying || n == 0 { return; }
        // A change made after undoing past the saved state makes that state
        // unreachable, so the buffer can no longer become clean via undo.
        if self.clean_valid && self.undo_len < self.clean_mark { self.clean_valid = false; }

        let ul = self.undo_len;
        if !self.undo_new_group && ul >= UNDO_HDR {
            let (p, m, k, g) = Ed::undo_read(ul);
            let start = ul - UNDO_HDR - m;
            if k == kind && n <= UNDO_CAP - ul {
                // Typing forward, or deleting forward with Delete/x: append.
                if (kind == U_INS && p + m == at_pos) || (kind == U_DEL && at_pos == p) {
                    unsafe { copy_nonoverlapping(src, up().add(start + m), n); }
                    Ed::undo_write(start + m + n, p, m + n, k, g);
                    self.undo_len = ul + n;
                    return;
                }
                // Backspacing: the new bytes precede the recorded ones.
                if kind == U_DEL && at_pos + n == p {
                    unsafe {
                        copy(up().add(start), up().add(start + n), m);
                        copy_nonoverlapping(src, up().add(start), n);
                    }
                    Ed::undo_write(start + n + m, at_pos, m + n, k, g);
                    self.undo_len = ul + n;
                    return;
                }
            }
        }

        let mut group = self.undo_new_group || ul == 0;
        let mut ul = ul;
        if n + UNDO_HDR > UNDO_CAP - ul {
            // Out of undo space: drop the history and start over.
            ul = 0;
            self.clean_valid = false;
            group = true;
            if n + UNDO_HDR > UNDO_CAP {
                self.undo_len = 0;
                self.undo_new_group = true;
                return;
            }
        }
        unsafe { copy_nonoverlapping(src, up().add(ul), n); }
        Ed::undo_write(ul + n, at_pos, n, kind, group);
        self.undo_len = ul + n + UNDO_HDR;
        self.undo_new_group = false;
    }

    fn undo(&mut self) {
        if self.undo_len < UNDO_HDR {
            self.error(b"Already at oldest change");
            return;
        }
        self.undo_replaying = true;
        let mut cursor = self.cursor_pos();
        loop {
            let ul = self.undo_len;
            if ul < UNDO_HDR { break; }
            let (p, m, k, g) = Ed::undo_read(ul);
            if m > ul - UNDO_HDR || p > self.len {
                self.undo_len = 0; // corrupt log; refuse to go further
                break;
            }
            let start = ul - UNDO_HDR - m;
            if k == U_INS {
                if m > self.len - p { self.undo_len = 0; break; }
                self.raw_delete(p, m);
            } else {
                if m > TEXT_CAP - self.len { self.undo_len = 0; break; }
                self.raw_insert(p, unsafe { up().add(start) }, m);
            }
            cursor = p;
            self.undo_len = start;
            if g { break; }
        }
        self.undo_replaying = false;
        self.undo_new_group = true;
        self.rebuild_lines();
        self.set_pos(cursor);
        self.dirty = !(self.clean_valid && self.clean_mark == self.undo_len);
        self.info(b"Undone");
    }

    fn mark_clean(&mut self) {
        self.dirty = false;
        self.clean_mark = self.undo_len;
        self.clean_valid = true;
        self.undo_new_group = true;
    }

    // ---------------------------------------------------------------------
    // File I/O
    // ---------------------------------------------------------------------
    fn detect_lang(&mut self) {
        let name = sub(&self.name, 0, self.name_len);
        let mut base_at = 0;
        let mut dot = None;
        let mut i = 0;
        for &b in name {
            if b == b'/' { base_at = i + 1; dot = None; }
            if b == b'.' { dot = Some(i); }
            i += 1;
        }
        let base = sub(name, base_at, name.len());
        let ext: &[u8] = match dot { Some(d) => sub(name, d + 1, name.len()), None => b"" };
        self.lang = if slice_eq_ci(base, b"makefile") || slice_eq_ci(base, b"gnumakefile")
            || slice_eq_ci(ext, b"mk") {
            Lang::Make
        } else if slice_eq_ci(ext, b"c") || slice_eq_ci(ext, b"h") {
            Lang::C
        } else if slice_eq_ci(ext, b"rs") {
            Lang::Rust
        } else if slice_eq_ci(ext, b"lua") {
            Lang::Lua
        } else if slice_eq_ci(ext, b"sh") || slice_eq_ci(ext, b"she") {
            Lang::Shell
        } else {
            Lang::Plain
        };
        // Makefile recipes require real tab characters.
        self.expandtab = self.lang != Lang::Make;
    }

    fn load(&mut self) {
        self.len = 0;
        self.truncated = false;
        self.crlf = false;
        self.row = 0;
        self.col = 0;
        self.top = 0;
        self.left = 0;
        self.want_vcol = 0;
        self.undo_len = 0;
        self.undo_new_group = true;

        let res = unsafe {
            vfs_read_file_by_name(self.name.as_ptr(), tp(), (TEXT_CAP + 1) as u32)
        };
        if res < 0 {
            self.rebuild_lines();
            self.mark_clean();
            self.info(b"[New File]");
            return;
        }
        let mut n = res as usize;
        if n > TEXT_CAP {
            n = TEXT_CAP;
            self.truncated = true;
        }

        // Normalise CRLF to LF in place and remember the file's style.
        let mut w = 0;
        for r in 0..n {
            let b = tget(r);
            if b == b'\r' && r + 1 < n && tget(r + 1) == b'\n' {
                self.crlf = true;
                continue;
            }
            unsafe { *tp().add(w) = b; }
            w += 1;
        }
        // The final line terminator is implied; it is written back on save.
        if w > 0 && tget(w - 1) == b'\n' { w -= 1; }
        // Enforce the line limit.
        let mut lines = 1;
        for i in 0..w {
            if tget(i) == b'\n' {
                if lines == MAX_LINES { w = i; self.truncated = true; break; }
                lines += 1;
            }
        }
        self.len = w;
        self.rebuild_lines();
        self.mark_clean();

        if self.truncated {
            self.error(b"File too large: only part loaded. :w refused, use :w!");
        } else {
            self.msg_clear();
            self.msg_num(self.lines);
            self.msg_push(b" lines, ");
            self.msg_num(n);
            self.msg_push(b" bytes");
            if self.crlf { self.msg_push(b" [CRLF]"); }
        }
    }

    /// Writes the buffer to the NUL-terminated path `name`.
    fn write_to(&mut self, name: *const u8, same_file: bool, force: bool) -> bool {
        if self.truncated && same_file && !force {
            self.error(b"File was only partly loaded; :w! overwrites it");
            return false;
        }
        let out = sp();
        let mut n = 0;
        for i in 0..self.len {
            let b = tget(i);
            if b == b'\n' && self.crlf {
                unsafe { *out.add(n) = b'\r'; }
                n += 1;
            }
            unsafe { *out.add(n) = b; }
            n += 1;
        }
        if self.len > 0 {
            if self.crlf { unsafe { *out.add(n) = b'\r'; } n += 1; }
            unsafe { *out.add(n) = b'\n'; }
            n += 1;
        }
        let res = unsafe { vfs_write_file(name, out, n as u32) };
        if res != 0 {
            self.error(b"Error: write failed!");
            return false;
        }
        self.mark_clean();
        self.msg_clear();
        self.msg_push(b"Written: ");
        self.msg_num(self.lines);
        self.msg_push(b" lines, ");
        self.msg_num(n);
        self.msg_push(b" bytes");
        true
    }

    /// `:w`, `:w!` and `:w NAME` (save-as, which switches to the new name).
    fn cmd_write(&mut self, force: bool, arg: &[u8]) -> bool {
        if arg.is_empty() {
            let name = self.name.as_ptr();
            return self.write_to(name, true, force);
        }
        if arg.len() >= NAME_CAP {
            self.error(b"File name too long");
            return false;
        }
        let mut path = [0u8; NAME_CAP];
        let mut i = 0;
        for &b in arg {
            if i < NAME_CAP - 1 { path[i] = b; i += 1; }
        }
        if !self.write_to(path.as_ptr(), false, force) { return false; }
        for j in 0..NAME_CAP { self.name[j] = path[j]; }
        self.name_len = i;
        self.truncated = false;
        let expandtab = self.expandtab;
        self.detect_lang();
        if self.lang != Lang::Make { self.expandtab = expandtab; }
        true
    }

    // ---------------------------------------------------------------------
    // Rendering
    // ---------------------------------------------------------------------
    fn gutter_width(&self) -> usize {
        if !self.number { return 0; }
        let d = digits(self.lines);
        (if d < 3 { 3 } else { d }) + 1
    }

    fn scroll(&mut self, text_cols: usize) {
        if self.row < self.top { self.top = self.row; }
        if self.row >= self.top + TEXT_ROWS { self.top = self.row + 1 - TEXT_ROWS; }
        let v = self.vcol_of(self.row, self.col);
        if v < self.left { self.left = v; }
        if v >= self.left + text_cols { self.left = v + 1 - text_cols; }
    }

    fn scan_line(&self, r: usize, d: &LangDef, in_block: &mut bool) {
        let p = unsafe { tp().add(self.line_start(r)) };
        let len = self.line_len(r);
        let first_nb = self.indent_len(r);
        let mut i = 0;
        while i < len {
            let (end, _) = token(p, len, i, first_nb, d, in_block);
            i = if end > i { end } else { i + 1 };
        }
    }

    fn render_line(&self, sr: usize, r: usize, d: Option<&LangDef>, in_block: &mut bool,
                   gutter: usize, text_cols: usize) {
        let p = unsafe { tp().add(self.line_start(r)) };
        let len = self.line_len(r);
        let first_nb = self.indent_len(r);
        let left = self.left;
        let right = left + text_cols;
        let mut v = 0;
        let mut i = 0;
        while i < len {
            let (end, attr) = match d {
                Some(d) => token(p, len, i, first_nb, d, in_block),
                None => (len, A_TEXT),
            };
            let end = if end > i { min(end, len) } else { i + 1 };
            while i < end {
                let b = at(p, i);
                if b == b'\t' {
                    let next = (v / TAB_STOP + 1) * TAB_STOP;
                    while v < next {
                        if v >= left && v < right { draw(gutter + v - left, sr, b' ', attr); }
                        v += 1;
                    }
                } else {
                    if v >= left && v < right {
                        if b >= 32 && b < 127 {
                            draw(gutter + v - left, sr, b, attr);
                        } else {
                            draw(gutter + v - left, sr, b'?', A_CTRL);
                        }
                    }
                    v += 1;
                }
                i += 1;
            }
        }
        let mut x = if v > left { v - left } else { 0 };
        while x < text_cols {
            draw(gutter + x, sr, b' ', A_TEXT);
            x += 1;
        }
    }

    fn render(&mut self) {
        let gutter = self.gutter_width();
        let text_cols = SCREEN_COLS - gutter;
        self.scroll(text_cols);

        let d = if self.syntax { lang_def(self.lang) } else { None };
        let mut in_block = false;
        if let Some(d) = d {
            if !d.block_open.is_empty() {
                for r in 0..self.top { self.scan_line(r, d, &mut in_block); }
            }
        }

        for sr in 0..TEXT_ROWS {
            let r = self.top + sr;
            if r < self.lines {
                if gutter > 0 {
                    let mut buf = [0u8; 12];
                    let n = fmt_num(r + 1, &mut buf);
                    for x in 0..gutter {
                        let pad = gutter - 1 - n;
                        let ch = if x >= pad && x < pad + n { buf[x - pad] } else { b' ' };
                        draw(x, sr, ch, A_GUTTER);
                    }
                }
                self.render_line(sr, r, d, &mut in_block, gutter, text_cols);
            } else {
                for x in 0..SCREEN_COLS {
                    if x == 0 { draw(x, sr, b'~', A_TILDE); } else { draw(x, sr, b' ', A_TEXT); }
                }
            }
        }

        self.render_status();

        if self.mode == Mode::Command {
            place_cursor(1 + self.cmd_len, STATUS_ROW);
        } else {
            let v = self.vcol_of(self.row, self.col);
            let x = gutter + if v > self.left { v - self.left } else { 0 };
            let y = if self.row > self.top { self.row - self.top } else { 0 };
            place_cursor(x, y);
        }
    }

    fn render_status(&self) {
        let mut ch = [b' '; SCREEN_COLS];
        let mut attr = [A_STATUS; SCREEN_COLS];

        fn put(ch: &mut [u8; SCREEN_COLS], attr: &mut [u8; SCREEN_COLS], x: &mut usize,
               limit: usize, s: &[u8], a: u8) {
            for &b in s {
                if *x < limit && *x < SCREEN_COLS {
                    ch[*x] = b;
                    attr[*x] = a;
                    *x += 1;
                }
            }
        }

        if self.mode == Mode::Command {
            for i in 0..SCREEN_COLS { attr[i] = A_CMDLINE; }
            let mut x = 0;
            put(&mut ch, &mut attr, &mut x, SCREEN_COLS, &[self.cmd_prefix], A_CMDLINE);
            put(&mut ch, &mut attr, &mut x, SCREEN_COLS, sub(&self.cmd, 0, self.cmd_len), A_CMDLINE);
        } else {
            // Right side: "Ln 12/340 Col 5"
            let mut right = [0u8; 40];
            let mut rn = 0;
            let mut num = [0u8; 12];
            {
                let mut push = |s: &[u8]| {
                    for &b in s { if rn < 40 { right[rn] = b; rn += 1; } }
                };
                push(b"Ln ");
                let n = fmt_num(self.row + 1, &mut num);
                push(sub(&num, 0, n));
                push(b"/");
                let n = fmt_num(self.lines, &mut num);
                push(sub(&num, 0, n));
                push(b" Col ");
                let n = fmt_num(self.vcol_of(self.row, self.col) + 1, &mut num);
                push(sub(&num, 0, n));
                push(b" ");
            }
            let limit = SCREEN_COLS - rn - 1;

            let mut x = 0;
            if self.mode == Mode::Insert {
                put(&mut ch, &mut attr, &mut x, limit, b" INSERT ", A_MODE_INSERT);
            } else {
                put(&mut ch, &mut attr, &mut x, limit, b" NORMAL ", A_MODE_NORMAL);
            }
            put(&mut ch, &mut attr, &mut x, limit, b" ", A_STATUS);
            put(&mut ch, &mut attr, &mut x, limit, sub(&self.name, 0, self.name_len), A_STATUS);
            if self.dirty { put(&mut ch, &mut attr, &mut x, limit, b" [+]", A_STATUS); }
            if self.truncated { put(&mut ch, &mut attr, &mut x, limit, b" [TRUNCATED]", A_ERROR); }
            if self.msg_len > 0 {
                put(&mut ch, &mut attr, &mut x, limit, b"  ", A_STATUS);
                let a = if self.msg_err { A_ERROR } else { A_STATUS };
                put(&mut ch, &mut attr, &mut x, limit, sub(&self.msg, 0, self.msg_len), a);
            }
            let mut rx = SCREEN_COLS - rn;
            put(&mut ch, &mut attr, &mut rx, SCREEN_COLS, sub(&right, 0, rn), A_STATUS);
        }

        for i in 0..SCREEN_COLS { draw(i, STATUS_ROW, ch[i], attr[i]); }
    }

    // ---------------------------------------------------------------------
    // Main loop
    // ---------------------------------------------------------------------
    fn run(&mut self) -> i32 {
        invalidate_screen();
        loop {
            self.clamp();
            self.render();
            let key = unsafe { get_char() };
            if key == KEY_CTRL_L {
                invalidate_screen();
                continue;
            }
            let quit = match self.mode {
                Mode::Normal => { self.normal_key(key); false }
                Mode::Insert => { self.insert_key(key); false }
                Mode::Command => self.command_key(key),
            };
            if quit {
                unsafe { clear_screen(); }
                return 0;
            }
        }
    }

    // ---------------------------------------------------------------------
    // Normal mode
    // ---------------------------------------------------------------------
    fn enter_insert(&mut self) {
        self.mode = Mode::Insert;
        self.msg_clear();
    }

    fn normal_key(&mut self, key: u8) {
        self.begin_group();
        self.msg_clear();
        let mut keep_want = false;

        if self.pending != 0 {
            let op = self.pending;
            self.pending = 0;
            self.operator(op, key);
            self.clamp();
            self.want_vcol = self.vcol_of(self.row, self.col);
            return;
        }

        match key {
            b'i' | KEY_INSERT => self.enter_insert(),
            b'a' => {
                if self.line_len(self.row) > 0 { self.col += 1; }
                self.enter_insert();
            }
            b'A' => { self.enter_insert(); self.col = self.line_len(self.row); }
            b'I' => { self.col = self.indent_len(self.row); self.enter_insert(); }
            b'o' => {
                self.enter_insert();
                self.col = self.line_len(self.row);
                self.newline();
            }
            b'O' => { self.enter_insert(); self.open_above(); }
            b':' | b'/' => {
                self.mode = Mode::Command;
                self.cmd_prefix = key;
                self.cmd_len = 0;
            }
            b'h' | KEY_LEFT => { if self.col > 0 { self.col -= 1; } }
            b'l' | KEY_RIGHT => {
                if self.col + 1 < self.line_len(self.row) { self.col += 1; }
            }
            b'j' | KEY_DOWN => { self.move_vertical(true, 1); keep_want = true; }
            b'k' | KEY_UP => { self.move_vertical(false, 1); keep_want = true; }
            KEY_PAGEDOWN => { self.move_vertical(true, TEXT_ROWS); keep_want = true; }
            KEY_PAGEUP => { self.move_vertical(false, TEXT_ROWS); keep_want = true; }
            b'0' | KEY_HOME => self.col = 0,
            b'^' => self.col = self.indent_len(self.row),
            b'$' | KEY_END => {
                self.col = self.line_len(self.row);
                self.want_vcol = usize::MAX;
                keep_want = true;
            }
            b'w' => self.word_forward(),
            b'b' => self.word_backward(),
            b'G' => { self.row = self.lines - 1; self.col = self.indent_len(self.row); }
            b'g' | b'd' | b'y' | b'>' | b'<' | b'r' => self.pending = key,
            b'x' | KEY_DELETE => {
                if self.line_len(self.row) > 0 {
                    let p = self.cursor_pos();
                    self.delete(p, 1);
                }
            }
            b'X' => {
                if self.col > 0 {
                    let p = self.cursor_pos();
                    self.delete(p - 1, 1);
                    self.col -= 1;
                }
            }
            b'D' => {
                let p = self.cursor_pos();
                let n = self.line_len(self.row) - self.col;
                self.delete(p, n);
            }
            b'J' => self.join_lines(),
            b'p' => self.paste(true),
            b'P' => self.paste(false),
            b'u' => self.undo(),
            b'n' => self.search_next(),
            _ => {}
        }

        self.clamp();
        if !keep_want { self.want_vcol = self.vcol_of(self.row, self.col); }
    }

    fn operator(&mut self, op: u8, key: u8) {
        match (op, key) {
            (b'd', b'd') => self.delete_line(),
            (b'y', b'y') => {
                if self.yank_line() { self.info(b"Line yanked"); }
            }
            (b'>', b'>') => self.shift_line(true),
            (b'<', b'<') => self.shift_line(false),
            (b'g', b'g') => { self.row = 0; self.col = self.indent_len(0); }
            (b'r', k) => {
                if (k >= 32 && k <= 126) || k == KEY_TAB {
                    if self.col < self.line_len(self.row) {
                        let p = self.cursor_pos();
                        self.delete(p, 1);
                        self.insert(p, &k as *const u8, 1);
                        self.set_pos(p);
                    }
                }
            }
            _ => {}
        }
    }

    fn word_forward(&mut self) {
        fn class(b: u8) -> u8 {
            if b == b' ' || b == b'\t' || b == b'\n' { 0 } else if is_ident(b) { 1 } else { 2 }
        }
        let mut p = self.cursor_pos();
        if p >= self.len { return; }
        let c = class(tget(p));
        if c != 0 {
            while p < self.len && class(tget(p)) == c { p += 1; }
        }
        while p < self.len && class(tget(p)) == 0 { p += 1; }
        self.set_pos(p);
    }

    fn word_backward(&mut self) {
        fn class(b: u8) -> u8 {
            if b == b' ' || b == b'\t' || b == b'\n' { 0 } else if is_ident(b) { 1 } else { 2 }
        }
        let mut p = self.cursor_pos();
        if p == 0 { return; }
        p -= 1;
        while p > 0 && class(tget(p)) == 0 { p -= 1; }
        let c = class(tget(p));
        while p > 0 && class(tget(p - 1)) == c { p -= 1; }
        self.set_pos(p);
    }

    fn yank_line(&mut self) -> bool {
        let s = self.line_start(self.row);
        let l = self.line_len(self.row);
        if l > YANK_CAP {
            self.error(b"Line too long to yank");
            return false;
        }
        unsafe { copy_nonoverlapping(tp().add(s), yp(), l); }
        self.yank_len = l;
        self.yank_valid = true;
        true
    }

    fn delete_line(&mut self) {
        self.yank_line();
        let r = self.row;
        if self.lines == 1 {
            let l = self.len;
            self.delete(0, l);
            self.row = 0;
        } else if r + 1 < self.lines {
            let s = self.line_start(r);
            let e = self.line_start(r + 1);
            self.delete(s, e - s);
        } else {
            // Last line: remove the line break that precedes it.
            let s = self.line_start(r) - 1;
            let n = self.len - s;
            self.delete(s, n);
            self.row = r - 1;
        }
        self.clamp();
        self.col = self.indent_len(self.row);
    }

    fn paste(&mut self, below: bool) {
        if !self.yank_valid {
            self.error(b"Nothing to paste");
            return;
        }
        let n = self.yank_len;
        if !self.can_insert(n + 1, 1) { return; }
        if below {
            let e = self.line_end(self.row);
            self.insert_bytes(e, b"\n");
            self.insert(e + 1, yp(), n);
            self.row += 1;
        } else {
            let s = self.line_start(self.row);
            self.insert(s, yp(), n);
            self.insert_bytes(s + n, b"\n");
        }
        self.col = self.indent_len(self.row);
    }

    fn shift_line(&mut self, right: bool) {
        let r = self.row;
        let s = self.line_start(r);
        if right {
            if self.line_len(r) == 0 { return; }
            if self.expandtab {
                self.insert_bytes(s, b"    ");
            } else {
                self.insert_bytes(s, b"\t");
            }
        } else {
            let ind = self.indent_len(r);
            if ind == 0 { return; }
            let n = if tget(s) == b'\t' {
                1
            } else {
                let mut m = 0;
                while m < INDENT_WIDTH && m < ind && tget(s + m) == b' ' { m += 1; }
                m
            };
            self.delete(s, n);
        }
        self.col = self.indent_len(r);
    }

    fn join_lines(&mut self) {
        let r = self.row;
        if r + 1 >= self.lines { return; }
        let e = self.line_end(r);
        let cur_len = self.line_len(r);
        let next_len = self.line_len(r + 1);
        let ws = self.indent_len(r + 1);
        self.delete(e, 1 + ws);
        let need_space = cur_len > 0 && ws < next_len && !is_blank(tget(e - 1));
        if need_space { self.insert_bytes(e, b" "); }
        self.set_pos(e);
    }

    fn search_next(&mut self) {
        let n = self.search_len;
        if n == 0 {
            self.error(b"No previous search");
            return;
        }
        let pat = self.search.as_ptr();
        let start = self.cursor_pos() + 1;
        let mut i = start;
        while i + n <= self.len {
            if bytes_eq(unsafe { tp().add(i) }, pat, n) { self.set_pos(i); return; }
            i += 1;
        }
        i = 0;
        while i < start && i + n <= self.len {
            if bytes_eq(unsafe { tp().add(i) }, pat, n) {
                self.set_pos(i);
                self.info(b"Search wrapped to top");
                return;
            }
            i += 1;
        }
        self.error(b"Pattern not found");
    }

    // ---------------------------------------------------------------------
    // Insert mode
    // ---------------------------------------------------------------------
    fn insert_key(&mut self, key: u8) {
        let mut keep_want = false;
        match key {
            KEY_ESC => {
                self.strip_blank_line();
                self.mode = Mode::Normal;
                if self.col > 0 { self.col -= 1; }
                self.begin_group();
            }
            KEY_LEFT => { if self.col > 0 { self.col -= 1; } self.begin_group(); }
            KEY_RIGHT => {
                if self.col < self.line_len(self.row) { self.col += 1; }
                self.begin_group();
            }
            KEY_UP => { self.move_vertical(false, 1); keep_want = true; self.begin_group(); }
            KEY_DOWN => { self.move_vertical(true, 1); keep_want = true; self.begin_group(); }
            KEY_PAGEUP => { self.move_vertical(false, TEXT_ROWS); keep_want = true; self.begin_group(); }
            KEY_PAGEDOWN => { self.move_vertical(true, TEXT_ROWS); keep_want = true; self.begin_group(); }
            KEY_HOME => { self.col = 0; self.begin_group(); }
            KEY_END => { self.col = self.line_len(self.row); self.begin_group(); }
            KEY_DELETE => {
                // At the end of a line this joins the next line.
                let p = self.cursor_pos();
                self.delete(p, 1);
            }
            KEY_BACKSPACE => self.backspace(),
            b'\n' | b'\r' => self.newline(),
            KEY_TAB => self.tab(),
            32..=126 => self.type_char(key),
            _ => {}
        }
        self.clamp();
        if !keep_want { self.want_vcol = self.vcol_of(self.row, self.col); }
    }

    fn type_char(&mut self, key: u8) {
        if key == b'}' { self.align_close_brace(); }
        let p = self.cursor_pos();
        if self.insert(p, &key as *const u8, 1) { self.set_pos(p + 1); }
    }

    fn tab(&mut self) {
        let p = self.cursor_pos();
        if self.expandtab {
            let v = self.vcol_of(self.row, self.col);
            let n = INDENT_WIDTH - v % INDENT_WIDTH;
            let spaces = [b' '; INDENT_WIDTH];
            if self.insert(p, spaces.as_ptr(), n) { self.set_pos(p + n); }
        } else if self.insert_bytes(p, b"\t") {
            self.set_pos(p + 1);
        }
    }

    fn backspace(&mut self) {
        let p = self.cursor_pos();
        if self.col == 0 {
            if self.row > 0 {
                self.delete(p - 1, 1);
                self.set_pos(p - 1);
            }
            return;
        }
        if self.expandtab {
            // Inside leading spaces, remove one soft-tab level at a time.
            let s = self.line_start(self.row);
            let mut all_spaces = true;
            for i in 0..self.col {
                if tget(s + i) != b' ' { all_spaces = false; break; }
            }
            if all_spaces {
                let target = (self.col - 1) / INDENT_WIDTH * INDENT_WIDTH;
                let n = self.col - target;
                self.delete(s + target, n);
                self.col = target;
                return;
            }
        }
        self.delete(p - 1, 1);
        self.set_pos(p - 1);
    }

    /// Enter: split the line, carrying the indentation over to the new line.
    fn newline(&mut self) {
        let r = self.row;
        let s = self.line_start(r);
        let len = self.line_len(r);
        let col = min(self.col, len);

        if !self.autoindent {
            let p = s + col;
            if self.insert_bytes(p, b"\n") { self.set_pos(p + 1); }
            return;
        }

        let ind = self.indent_len(r);
        let keep = min(min(ind, col), MAX_INDENT);
        let mut buf = [0u8; 2 * MAX_INDENT + 2 * INDENT_WIDTH + 4];
        let mut n = 0;
        buf[n] = b'\n';
        n += 1;
        unsafe { copy_nonoverlapping(tp().add(s), buf.as_mut_ptr().add(n), keep); }
        n += keep;

        // Smart indentation around braces (C and Rust).
        let mut opens = false;
        let mut closes = false;
        let mut ws_after = 0;
        while col + ws_after < len && is_blank(tget(s + col + ws_after)) { ws_after += 1; }
        if self.braces() {
            let mut j = col;
            while j > 0 && is_blank(tget(s + j - 1)) { j -= 1; }
            opens = j > 0 && tget(s + j - 1) == b'{';
            closes = col + ws_after < len && tget(s + col + ws_after) == b'}';
        }
        if opens {
            if self.expandtab {
                for _ in 0..INDENT_WIDTH { buf[n] = b' '; n += 1; }
            } else {
                buf[n] = b'\t';
                n += 1;
            }
        }
        let cursor_off = n;
        if opens && closes {
            // "{|}" becomes three lines with the cursor on the indented middle one.
            buf[n] = b'\n';
            n += 1;
            unsafe { copy_nonoverlapping(tp().add(s), buf.as_mut_ptr().add(n), keep); }
            n += keep;
        }

        let p;
        if ind == len {
            // A whitespace-only line keeps no trailing blanks.
            self.delete(s, len);
            p = s;
        } else {
            // Blanks after the cursor would double the new indentation.
            self.delete(s + col, ws_after);
            p = s + col;
        }
        if self.insert(p, buf.as_ptr(), n) {
            self.set_pos(p + cursor_off);
        } else {
            self.set_pos(p);
        }
    }

    /// `O`: open a line above the cursor with the same indentation.
    fn open_above(&mut self) {
        let r = self.row;
        let s = self.line_start(r);
        let keep = if self.autoindent { min(self.indent_len(r), MAX_INDENT) } else { 0 };
        let mut buf = [0u8; MAX_INDENT + 1];
        unsafe { copy_nonoverlapping(tp().add(s), buf.as_mut_ptr(), keep); }
        buf[keep] = b'\n';
        if self.insert(s, buf.as_ptr(), keep + 1) {
            self.row = r;
            self.col = keep;
        }
    }

    /// Typing '}' on an otherwise blank line aligns it with its matching '{'.
    fn align_close_brace(&mut self) {
        if !self.autoindent || !self.braces() { return; }
        let r = self.row;
        let s = self.line_start(r);
        let col = self.col;
        if col == 0 || col > MAX_INDENT || self.indent_len(r) < col { return; }

        let mut depth = 0usize;
        let mut i = s;
        let mut found = None;
        while i > 0 {
            i -= 1;
            let b = tget(i);
            if b == b'}' {
                depth += 1;
            } else if b == b'{' {
                if depth == 0 { found = Some(i); break; }
                depth -= 1;
            }
        }

        let mut buf = [0u8; MAX_INDENT];
        let mut n;
        match found {
            Some(fp) => {
                let fr = self.row_of(fp);
                n = min(self.indent_len(fr), MAX_INDENT);
                unsafe { copy_nonoverlapping(tp().add(self.line_start(fr)), buf.as_mut_ptr(), n); }
            }
            None => {
                n = col;
                unsafe { copy_nonoverlapping(tp().add(s), buf.as_mut_ptr(), n); }
                if n > 0 && buf[n - 1] == b'\t' {
                    n -= 1;
                } else {
                    let mut m = 0;
                    while n > 0 && m < INDENT_WIDTH && buf[n - 1] == b' ' { n -= 1; m += 1; }
                }
            }
        }
        if n == col && bytes_eq(buf.as_ptr(), unsafe { tp().add(s) }, n) { return; }
        self.delete(s, col);
        if self.insert(s, buf.as_ptr(), n) { self.col = n; } else { self.col = 0; }
    }

    /// Leaving insert mode drops indentation left on an otherwise empty line.
    fn strip_blank_line(&mut self) {
        if !self.autoindent { return; }
        let r = self.row;
        let l = self.line_len(r);
        if l > 0 && self.indent_len(r) == l {
            let s = self.line_start(r);
            self.delete(s, l);
            self.col = 0;
        }
    }

    // ---------------------------------------------------------------------
    // Command line
    // ---------------------------------------------------------------------
    fn command_key(&mut self, key: u8) -> bool {
        match key {
            KEY_ESC => { self.mode = Mode::Normal; false }
            KEY_BACKSPACE => {
                if self.cmd_len > 0 { self.cmd_len -= 1; } else { self.mode = Mode::Normal; }
                false
            }
            b'\n' | b'\r' => {
                self.mode = Mode::Normal;
                let quit = self.execute();
                self.clamp();
                self.want_vcol = self.vcol_of(self.row, self.col);
                quit
            }
            32..=126 => {
                if self.cmd_len < CMD_CAP - 1 {
                    self.cmd[self.cmd_len] = key;
                    self.cmd_len += 1;
                }
                false
            }
            _ => false,
        }
    }

    fn execute(&mut self) -> bool {
        let mut buf = [0u8; CMD_CAP];
        let n = min(self.cmd_len, CMD_CAP);
        for i in 0..n { buf[i] = self.cmd[i]; }
        let line = sub(&buf, 0, n);

        if self.cmd_prefix == b'/' {
            if !line.is_empty() {
                let m = min(line.len(), SEARCH_CAP);
                for i in 0..m { self.search[i] = buf[i]; }
                self.search_len = m;
            }
            self.search_next();
            return false;
        }

        let line = trim(line);
        if line.is_empty() { return false; }

        // :<number> jumps to a line.
        let mut all_digits = true;
        let mut value = 0usize;
        for &b in line {
            if !is_digit(b) { all_digits = false; break; }
            value = value.saturating_mul(10).saturating_add((b - b'0') as usize);
        }
        if all_digits {
            self.row = if value == 0 { 0 } else { min(value - 1, self.lines - 1) };
            self.col = self.indent_len(self.row);
            return false;
        }

        let mut split = 0;
        while split < line.len() && !is_blank(unsafe { *line.as_ptr().add(split) }) { split += 1; }
        let word = sub(line, 0, split);
        let arg = trim(sub(line, split, line.len()));

        if slice_eq(word, b"w") || slice_eq(word, b"w!") {
            self.cmd_write(slice_eq(word, b"w!"), arg);
        } else if slice_eq(word, b"wq") || slice_eq(word, b"wq!") {
            return self.cmd_write(slice_eq(word, b"wq!"), arg);
        } else if slice_eq(word, b"x") {
            if !self.dirty { return true; }
            return self.cmd_write(false, arg);
        } else if slice_eq(word, b"q") {
            if self.dirty {
                self.error(b"Unsaved changes (:wq saves, :q! discards)");
                return false;
            }
            return true;
        } else if slice_eq(word, b"q!") {
            return true;
        } else if slice_eq(word, b"e!") {
            self.load();
        } else if slice_eq(word, b"set") || slice_eq(word, b"se") {
            self.set_options(arg);
        } else if slice_eq(word, b"syntax") || slice_eq(word, b"syn") {
            if slice_eq(arg, b"on") {
                self.syntax = true;
            } else if slice_eq(arg, b"off") {
                self.syntax = false;
            } else {
                self.error(b"Usage: :syntax on|off");
            }
        } else if slice_eq(word, b"help") || slice_eq(word, b"h") {
            self.info(b":w [f] :q :q! :wq :x :e! :N  /text n  dd yy p u >> <<  :set ai et nu");
        } else {
            self.error(b"Unknown command (try :help)");
        }
        false
    }

    fn set_options(&mut self, arg: &[u8]) {
        if arg.is_empty() {
            self.msg_clear();
            self.msg_push(if self.autoindent { b"ai " } else { b"noai " });
            self.msg_push(if self.expandtab { b"et " } else { b"noet " });
            self.msg_push(if self.number { b"nu " } else { b"nonu " });
            self.msg_push(if self.syntax { b"syntax=on" } else { b"syntax=off" });
            return;
        }
        let mut i = 0;
        while i < arg.len() {
            while i < arg.len() && is_blank(unsafe { *arg.as_ptr().add(i) }) { i += 1; }
            let start = i;
            while i < arg.len() && !is_blank(unsafe { *arg.as_ptr().add(i) }) { i += 1; }
            let opt = sub(arg, start, i);
            if opt.is_empty() { break; }
            if slice_eq(opt, b"ai") || slice_eq(opt, b"autoindent") {
                self.autoindent = true;
            } else if slice_eq(opt, b"noai") || slice_eq(opt, b"noautoindent") {
                self.autoindent = false;
            } else if slice_eq(opt, b"et") || slice_eq(opt, b"expandtab") {
                self.expandtab = true;
            } else if slice_eq(opt, b"noet") || slice_eq(opt, b"noexpandtab") {
                self.expandtab = false;
            } else if slice_eq(opt, b"nu") || slice_eq(opt, b"number") {
                self.number = true;
            } else if slice_eq(opt, b"nonu") || slice_eq(opt, b"nonumber") {
                self.number = false;
            } else {
                self.error(b"Unknown option (ai, et, nu and their no- forms)");
                return;
            }
        }
    }
}

// Panic handler for the freestanding environment
#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    unsafe { exit(101) }
}
