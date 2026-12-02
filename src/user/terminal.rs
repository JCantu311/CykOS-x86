//! CykShell terminal.
//!
//! The shell is the terminal for the programs it runs. The kernel hands it the
//! console side of every user program (see src/kernel/terminal.h):
//!
//! * output: a VT100/xterm-compatible escape sequence interpreter (cursor
//!   movement, erase, insert/delete, scroll regions, SGR colours, alternate
//!   screen, DEC line drawing, UTF-8 mapped to the VGA code page);
//! * input: a POSIX line discipline (canonical line editing with echo, or raw
//!   byte-at-a-time input with VMIN/VTIME), translating keys such as arrows,
//!   F1-F12 and Alt/Ctrl combinations into xterm escape sequences;
//! * ioctl: Linux TCGETS/TCSETS*/TIOCGWINSZ/FIONREAD/TCFLSH.

#![allow(dead_code)]

use core::ptr::addr_of_mut;

extern "C" {
    fn console_get_size(columns: *mut i32, rows: *mut i32);
    fn console_put_cell(x: i32, y: i32, character: u8, attr: u8);
    fn console_get_cell(x: i32, y: i32) -> u32;
    fn console_fill_row(y: i32, x0: i32, x1: i32, attr: u8);
    fn console_scroll_rows(top: i32, bottom: i32, lines: i32, attr: u8);
    fn console_set_cursor_visible(visible: i32);
    fn get_cursor_pos(x: *mut i32, y: *mut i32);
    fn set_cursor_pos(x: i32, y: i32);
    fn keyboard_try_get_key() -> i32;
    fn keyboard_irq_set_interrupt_key(enabled: i32);
    fn sched_sleep_ms(ms: u32);
    fn idt_get_millis() -> u32;
    fn terminal_register(ops: *const TerminalOps);
    fn terminal_mouse_poll(out: *mut MouseState, width: i32, height: i32) -> i32;
    fn calloc(count: usize, size: usize) -> *mut u8;
}

/// Mirrors cyk_mouse_state_t (src/kernel/module.h).
#[repr(C)]
#[derive(Copy, Clone)]
struct MouseState {
    x: i32,
    y: i32,
    buttons: i32,
    wheel: i32,
}

#[repr(C)]
pub struct TerminalOps {
    write: extern "C" fn(*const u8, u32, i32) -> i32,
    read: extern "C" fn(*mut u8, u32, i32) -> i32,
    poll_in: extern "C" fn() -> i32,
    ioctl: extern "C" fn(u32, *mut u8) -> i32,
    program_reset: extern "C" fn(),
}

static OPS: TerminalOps = TerminalOps {
    write: term_write,
    read: term_read,
    poll_in: term_poll_in,
    ioctl: term_ioctl,
    program_reset: term_program_reset,
};

/// Registers the terminal with the kernel. Called once at shell start-up.
pub fn init() {
    unsafe {
        let t = term();
        t.reset_all();
        terminal_register(&OPS);
    }
}

// ---------------------------------------------------------------------------
// termios (Linux i386 kernel layout)
// ---------------------------------------------------------------------------

#[repr(C)]
#[derive(Copy, Clone)]
struct Termios {
    iflag: u32,
    oflag: u32,
    cflag: u32,
    lflag: u32,
    line: u8,
    cc: [u8; 19],
}

const IGNCR: u32 = 0o200;
const ICRNL: u32 = 0o400;
const INLCR: u32 = 0o100;
const ISTRIP: u32 = 0o40;
const IXON: u32 = 0o2000;
const OPOST: u32 = 0o1;
const ONLCR: u32 = 0o4;
const ISIG: u32 = 0o1;
const ICANON: u32 = 0o2;
const ECHO: u32 = 0o10;
const ECHOE: u32 = 0o20;
const ECHOK: u32 = 0o40;
const ECHONL: u32 = 0o100;
const NOFLSH: u32 = 0o200;
const ECHOCTL: u32 = 0o1000;
const ECHOKE: u32 = 0o4000;
const IEXTEN: u32 = 0o100000;

const VINTR: usize = 0;
const VQUIT: usize = 1;
const VERASE: usize = 2;
const VKILL: usize = 3;
const VEOF: usize = 4;
const VTIME: usize = 5;
const VMIN: usize = 6;
const VSTART: usize = 8;
const VSTOP: usize = 9;
const VSUSP: usize = 10;
const VEOL: usize = 11;
const VREPRINT: usize = 12;
const VDISCARD: usize = 13;
const VWERASE: usize = 14;
const VLNEXT: usize = 15;
const VEOL2: usize = 16;

const fn default_termios() -> Termios {
    let mut cc = [0u8; 19];
    cc[VINTR] = 0x03;
    cc[VQUIT] = 0x1C;
    cc[VERASE] = 0x7F;
    cc[VKILL] = 0x15;
    cc[VEOF] = 0x04;
    cc[VTIME] = 0;
    cc[VMIN] = 1;
    cc[VSTART] = 0x11;
    cc[VSTOP] = 0x13;
    cc[VSUSP] = 0x1A;
    cc[VREPRINT] = 0x12;
    cc[VDISCARD] = 0x0F;
    cc[VWERASE] = 0x17;
    cc[VLNEXT] = 0x16;
    Termios {
        iflag: ICRNL | IXON,
        oflag: OPOST | ONLCR,
        cflag: 0o17 | 0o60 | 0o200 | 0o2000, // B38400 | CS8 | CREAD | HUPCL
        lflag: ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN,
        line: 0,
        cc,
    }
}

const TCGETS: u32 = 0x5401;
const TCSETS: u32 = 0x5402;
const TCSETSW: u32 = 0x5403;
const TCSETSF: u32 = 0x5404;
const TCSBRK: u32 = 0x5409;
const TCXONC: u32 = 0x540A;
const TCFLSH: u32 = 0x540B;
const TIOCGWINSZ: u32 = 0x5413;
const TIOCSWINSZ: u32 = 0x5414;
const FIONREAD: u32 = 0x541B;

const EAGAIN: i32 = 11;
const EINVAL: i32 = 22;
const ENOTTY: i32 = 25;
const READ_INTERRUPT: i32 = -4;

// ---------------------------------------------------------------------------
// Key codes from the keyboard driver (src/kernel/cykastd.h, module.h)
// ---------------------------------------------------------------------------

const KEY_UP: u8 = 0x80;
const KEY_DOWN: u8 = 0x81;
const KEY_LEFT: u8 = 0x82;
const KEY_RIGHT: u8 = 0x83;
const KEY_HOME: u8 = 0x84;
const KEY_END: u8 = 0x85;
const KEY_PAGEUP: u8 = 0x86;
const KEY_PAGEDOWN: u8 = 0x87;
const KEY_INSERT: u8 = 0x88;
const KEY_DELETE: u8 = 0x89;
const KEY_F1: u8 = 0x8B;
const KEY_F12: u8 = 0x96;
const KEY_BACKTAB: u8 = 0x97;
const KEY_MENU: u8 = 0x98;
const KEY_KP5: u8 = 0x99;

const MOD_SHIFT: u32 = 0x0003;
const MOD_CTRL: u32 = 0x000C;
const MOD_ALT: u32 = 0x0030;

// ---------------------------------------------------------------------------
// Terminal state
// ---------------------------------------------------------------------------

const DEFAULT_FG: u8 = 15; // matches the kernel console colour (white)
const DEFAULT_BG: u8 = 0;
const COLOR_DEFAULT: u8 = 0xFF;
const MAX_PARAMS: usize = 16;
const INPUT_CAP: usize = 1024;
const MAX_COLS: usize = 132;
const MAX_ROWS: usize = 60;

#[derive(Copy, Clone, PartialEq)]
enum State {
    Ground,
    Escape,
    EscapeCharset(u8),
    Csi,
    String, // OSC / DCS / APC: skipped until BEL or ST
    StringEscape,
}

#[derive(Copy, Clone)]
struct Attr {
    fg: u8, // ANSI colour 0-15 or COLOR_DEFAULT
    bg: u8,
    bold: bool,
    reverse: bool,
}

const ATTR_DEFAULT: Attr = Attr { fg: COLOR_DEFAULT, bg: COLOR_DEFAULT, bold: false, reverse: false };

struct Term {
    cols: i32,
    rows: i32,
    // output
    x: i32,
    y: i32,
    wrap_pending: bool,
    attr: Attr,
    error_output: bool,
    saved_x: i32,
    saved_y: i32,
    saved_attr: Attr,
    top: i32,
    bottom: i32,
    autowrap: bool,
    cursor_visible: bool,
    app_cursor_keys: bool,
    // xterm mouse reporting: 0 off, 1000 clicks, 1002 drags, 1003 all motion
    mouse_mode: u32,
    mouse_sgr: bool,         // mode 1006: ESC [ < b ; x ; y M/m
    mouse_cx: i32,           // pointer cell
    mouse_cy: i32,
    mouse_buttons: i32,
    pointer_shown: bool,
    pointer_saved: u32,      // cell under the pointer
    charset: [bool; 2], // G0/G1 designated as DEC line drawing
    shift_out: bool,
    state: State,
    params: [u32; MAX_PARAMS],
    nparams: usize,
    param_started: bool,
    private: u8,
    intermediate: u8,
    utf8: [u8; 4],
    utf8_len: usize,
    utf8_need: usize,
    alt_active: bool,
    alt_x: i32,
    alt_y: i32,
    alt_cells: *mut u16, // MAX_COLS * MAX_ROWS saved cells, allocated on first use
    // input
    termios: Termios,
    queue: [u16; INPUT_CAP], // processed input; 0x100 marks end-of-file (VEOF)
    q_head: usize,
    q_len: usize,
    lines: usize, // complete lines (canonical) in the queue
    edit: [u8; 512], // canonical line being edited
    edit_len: usize,
    edit_columns: [u8; 512], // echo width of each edited byte
    literal_next: bool,
    interrupt: bool,
    replies: [u8; 32], // terminal reports (DSR/DA) waiting to be read
    replies_len: usize,
}

static mut TERM: Term = Term {
    cols: 80,
    rows: 25,
    x: 0,
    y: 0,
    wrap_pending: false,
    attr: ATTR_DEFAULT,
    error_output: false,
    saved_x: 0,
    saved_y: 0,
    saved_attr: ATTR_DEFAULT,
    top: 0,
    bottom: 24,
    autowrap: true,
    cursor_visible: true,
    app_cursor_keys: false,
    mouse_mode: 0,
    mouse_sgr: false,
    mouse_cx: 40,
    mouse_cy: 12,
    mouse_buttons: 0,
    pointer_shown: false,
    pointer_saved: 0,
    charset: [false, false],
    shift_out: false,
    state: State::Ground,
    params: [0; MAX_PARAMS],
    nparams: 0,
    param_started: false,
    private: 0,
    intermediate: 0,
    utf8: [0; 4],
    utf8_len: 0,
    utf8_need: 0,
    alt_active: false,
    alt_x: 0,
    alt_y: 0,
    alt_cells: core::ptr::null_mut(),
    termios: default_termios(),
    queue: [0; INPUT_CAP],
    q_head: 0,
    q_len: 0,
    lines: 0,
    edit: [0; 512],
    edit_len: 0,
    edit_columns: [0; 512],
    literal_next: false,
    interrupt: false,
    replies: [0; 32],
    replies_len: 0,
};

unsafe fn term() -> &'static mut Term {
    &mut *addr_of_mut!(TERM)
}

/// Runs `f` with interrupts disabled (output must not interleave between a
/// program's write and an echo from a blocked read).
fn without_interrupts<R>(f: impl FnOnce() -> R) -> R {
    let flags: u32;
    unsafe {
        core::arch::asm!("pushfd", "pop {0}", "cli", out(reg) flags);
    }
    let r = f();
    if flags & 0x200 != 0 {
        unsafe { core::arch::asm!("sti"); }
    }
    r
}

// ANSI colour index -> VGA colour index.
const ANSI_TO_VGA: [u8; 8] = [0, 4, 2, 6, 1, 5, 3, 7];

impl Term {
    fn reset_all(&mut self) {
        let (mut c, mut r) = (80i32, 25i32);
        unsafe { console_get_size(&mut c, &mut r); }
        self.cols = c.max(1).min(MAX_COLS as i32);
        self.rows = r.max(1).min(MAX_ROWS as i32);
        self.reset_output();
        self.termios = default_termios();
        self.flush_input();
    }

    fn reset_output(&mut self) {
        if self.alt_active {
            self.leave_alt_screen();
        }
        self.attr = ATTR_DEFAULT;
        self.saved_attr = ATTR_DEFAULT;
        self.wrap_pending = false;
        self.top = 0;
        self.bottom = self.rows - 1;
        self.autowrap = true;
        self.app_cursor_keys = false;
        self.hide_pointer();
        self.mouse_mode = 0;
        self.mouse_sgr = false;
        self.charset = [false, false];
        self.shift_out = false;
        self.state = State::Ground;
        self.utf8_len = 0;
        self.utf8_need = 0;
        if !self.cursor_visible {
            self.cursor_visible = true;
        }
        unsafe { console_set_cursor_visible(1); }
    }

    fn flush_input(&mut self) {
        self.q_head = 0;
        self.q_len = 0;
        self.lines = 0;
        self.edit_len = 0;
        self.literal_next = false;
        self.interrupt = false;
        self.replies_len = 0;
    }

    // ----------------------------------------------------------------- output

    fn vga_attr(&self) -> u8 {
        let a = self.attr;
        let mut fg = if a.fg == COLOR_DEFAULT {
            if self.error_output && a.bg == COLOR_DEFAULT && !a.reverse { 12 } else { DEFAULT_FG }
        } else {
            ANSI_TO_VGA[(a.fg & 7) as usize] | (a.fg & 8)
        };
        if a.bold && a.fg != COLOR_DEFAULT {
            fg |= 8;
        }
        let mut bg = if a.bg == COLOR_DEFAULT { DEFAULT_BG } else { ANSI_TO_VGA[(a.bg & 7) as usize] };
        if a.reverse {
            let f = fg;
            fg = bg | if a.bold { 8 } else { 0 };
            bg = f & 7;
        }
        (bg << 4) | (fg & 0x0F)
    }

    /// Attribute used for erased cells: the current background only.
    fn blank_attr(&self) -> u8 {
        let bg = if self.attr.reverse {
            if self.attr.fg == COLOR_DEFAULT { DEFAULT_FG & 7 } else { ANSI_TO_VGA[(self.attr.fg & 7) as usize] }
        } else if self.attr.bg == COLOR_DEFAULT {
            DEFAULT_BG
        } else {
            ANSI_TO_VGA[(self.attr.bg & 7) as usize]
        };
        (bg << 4) | DEFAULT_FG
    }

    fn sync_cursor_from_console(&mut self) {
        let (mut kx, mut ky) = (0i32, 0i32);
        unsafe { get_cursor_pos(&mut kx, &mut ky); }
        if kx != self.x || ky != self.y {
            // Someone else (the kernel or the shell) moved the cursor.
            self.x = kx.max(0).min(self.cols - 1);
            self.y = ky.max(0).min(self.rows - 1);
            self.wrap_pending = false;
        }
    }

    fn publish_cursor(&self) {
        unsafe { set_cursor_pos(self.x, self.y); }
    }

    fn scroll_up(&mut self, n: i32) {
        unsafe { console_scroll_rows(self.top, self.bottom, n, self.blank_attr()); }
    }

    fn scroll_down(&mut self, n: i32) {
        unsafe { console_scroll_rows(self.top, self.bottom, -n, self.blank_attr()); }
    }

    fn line_feed(&mut self) {
        self.wrap_pending = false;
        if self.y == self.bottom {
            self.scroll_up(1);
        } else if self.y < self.rows - 1 {
            self.y += 1;
        }
    }

    fn reverse_index(&mut self) {
        self.wrap_pending = false;
        if self.y == self.top {
            self.scroll_down(1);
        } else if self.y > 0 {
            self.y -= 1;
        }
    }

    fn put_glyph(&mut self, ch: u8) {
        if self.wrap_pending {
            if self.autowrap {
                self.x = 0;
                self.line_feed();
            }
            self.wrap_pending = false;
        }
        unsafe { console_put_cell(self.x, self.y, ch, self.vga_attr()); }
        if self.x >= self.cols - 1 {
            self.x = self.cols - 1;
            self.wrap_pending = true;
        } else {
            self.x += 1;
        }
    }

    fn put_codepoint(&mut self, cp: u32) {
        let ch = if cp < 0x80 {
            let g = if self.shift_out { 1 } else { 0 };
            if self.charset[g] { dec_graphics(cp as u8) } else { cp as u8 }
        } else {
            unicode_to_cp437(cp)
        };
        if ch == 0 { return; } // zero-width character
        self.put_glyph(ch);
    }

    fn control(&mut self, b: u8) {
        match b {
            0x07 => {}
            0x08 => {
                if self.x > 0 { self.x -= 1; }
                self.wrap_pending = false;
            }
            0x09 => {
                let next = ((self.x / 8) + 1) * 8;
                self.x = next.min(self.cols - 1);
                self.wrap_pending = false;
            }
            0x0A | 0x0B | 0x0C => {
                let crlf = b == 0x0A && self.termios.oflag & (OPOST | ONLCR) == (OPOST | ONLCR);
                if crlf { self.x = 0; }
                self.line_feed();
            }
            0x0D => {
                self.x = 0;
                self.wrap_pending = false;
            }
            0x0E => self.shift_out = true,
            0x0F => self.shift_out = false,
            _ => {}
        }
    }

    fn output_byte(&mut self, b: u8) {
        match self.state {
            State::Ground => self.ground_byte(b),
            State::Escape => self.escape_byte(b),
            State::EscapeCharset(slot) => {
                if slot < 2 {
                    self.charset[slot as usize] = b == b'0';
                }
                self.state = State::Ground;
            }
            State::Csi => self.csi_byte(b),
            State::String => {
                if b == 0x07 { self.state = State::Ground; }
                else if b == 0x1B { self.state = State::StringEscape; }
            }
            State::StringEscape => {
                self.state = if b == b'\\' { State::Ground } else { State::String };
            }
        }
    }

    fn flush_utf8_raw(&mut self) {
        // Not valid UTF-8: show the bytes in the VGA code page.
        let n = self.utf8_len;
        self.utf8_len = 0;
        self.utf8_need = 0;
        for i in 0..n {
            let raw = self.utf8[i];
            self.put_glyph(raw);
        }
    }

    fn ground_byte(&mut self, b: u8) {
        if self.utf8_need > 0 {
            if b & 0xC0 == 0x80 {
                self.utf8[self.utf8_len] = b;
                self.utf8_len += 1;
                if self.utf8_len == self.utf8_need {
                    let cp = decode_utf8(&self.utf8[..self.utf8_len]);
                    self.utf8_len = 0;
                    self.utf8_need = 0;
                    match cp {
                        Some(cp) => self.put_codepoint(cp),
                        None => self.put_glyph(b'?'),
                    }
                }
                return;
            }
            self.flush_utf8_raw();
        }
        match b {
            0x1B => {
                self.state = State::Escape;
            }
            0x00..=0x1F => self.control(b),
            0x7F => {}
            0x80..=0xFF => {
                let need = if b & 0xE0 == 0xC0 { 2 } else if b & 0xF0 == 0xE0 { 3 }
                           else if b & 0xF8 == 0xF0 { 4 } else { 0 };
                if need == 0 {
                    self.put_glyph(b);
                } else {
                    self.utf8[0] = b;
                    self.utf8_len = 1;
                    self.utf8_need = need;
                }
            }
            _ => self.put_codepoint(b as u32),
        }
    }

    fn escape_byte(&mut self, b: u8) {
        self.state = State::Ground;
        match b {
            b'[' => {
                self.state = State::Csi;
                self.nparams = 0;
                self.param_started = false;
                self.params = [0; MAX_PARAMS];
                self.private = 0;
                self.intermediate = 0;
            }
            b']' | b'P' | b'_' | b'^' | b'X' => self.state = State::String,
            b'(' => self.state = State::EscapeCharset(0),
            b')' => self.state = State::EscapeCharset(1),
            b'*' | b'+' | b'-' | b'.' | b'/' | b'#' | b'%' => self.state = State::EscapeCharset(2),
            b'7' => self.save_cursor(),
            b'8' => self.restore_cursor(),
            b'D' => self.line_feed(),
            b'E' => { self.x = 0; self.line_feed(); }
            b'M' => self.reverse_index(),
            b'c' => {
                self.reset_output();
                self.erase_display(2);
                self.x = 0;
                self.y = 0;
            }
            b'=' | b'>' => {} // keypad modes
            0x1B => self.state = State::Escape,
            _ => {}
        }
    }

    fn csi_byte(&mut self, b: u8) {
        match b {
            b'0'..=b'9' => {
                if self.nparams == 0 { self.nparams = 1; }
                let i = self.nparams - 1;
                if i < MAX_PARAMS {
                    self.params[i] = (self.params[i].saturating_mul(10) + (b - b'0') as u32).min(65535);
                }
                self.param_started = true;
            }
            b';' | b':' => {
                if self.nparams == 0 { self.nparams = 1; }
                if self.nparams < MAX_PARAMS { self.nparams += 1; }
            }
            b'?' | b'>' | b'<' | b'=' => self.private = b,
            0x20..=0x2F => self.intermediate = b,
            0x40..=0x7E => {
                self.state = State::Ground;
                self.csi_dispatch(b);
            }
            0x1B => self.state = State::Escape,
            0x18 | 0x1A => self.state = State::Ground,
            0x00..=0x1F => self.control(b),
            _ => self.state = State::Ground,
        }
    }

    fn param(&self, i: usize, default: u32) -> u32 {
        if i < self.nparams && self.params[i] != 0 { self.params[i] } else { default }
    }

    fn csi_dispatch(&mut self, f: u8) {
        if self.intermediate != 0 && !(f == b'q' || f == b'p') {
            return;
        }
        let n = self.param(0, 1) as i32;
        match (self.private, f) {
            (b'?', b'h') | (b'?', b'l') => {
                let set = f == b'h';
                for i in 0..self.nparams.max(1) {
                    match self.params[i] {
                        1 => self.app_cursor_keys = set,
                        7 => self.autowrap = set,
                        1000 | 1002 | 1003 => {
                            self.hide_pointer();
                            self.mouse_mode = if set { self.params[i] } else { 0 };
                            if set {
                                let mut m = MouseState { x: 0, y: 0, buttons: 0, wheel: 0 };
                                let (w, h) = (self.cols * 8, self.rows * 16);
                                if unsafe { terminal_mouse_poll(&mut m, w, h) } == 0 {
                                    self.mouse_cx = m.x / 8;
                                    self.mouse_cy = m.y / 16;
                                    self.mouse_buttons = m.buttons;
                                }
                            }
                        }
                        1006 => self.mouse_sgr = set,
                        25 => {
                            self.cursor_visible = set;
                            unsafe { console_set_cursor_visible(set as i32); }
                        }
                        47 | 1047 | 1049 => {
                            if set { self.enter_alt_screen(); } else { self.leave_alt_screen(); }
                        }
                        _ => {}
                    }
                }
            }
            (0, b'A') => { self.y = (self.y - n).max(if self.y >= self.top { self.top } else { 0 }); self.wrap_pending = false; }
            (0, b'B') | (0, b'e') => { self.y = (self.y + n).min(if self.y <= self.bottom { self.bottom } else { self.rows - 1 }); self.wrap_pending = false; }
            (0, b'C') | (0, b'a') => { self.x = (self.x + n).min(self.cols - 1); self.wrap_pending = false; }
            (0, b'D') => { self.x = (self.x - n).max(0); self.wrap_pending = false; }
            (0, b'E') => { self.y = (self.y + n).min(self.bottom); self.x = 0; self.wrap_pending = false; }
            (0, b'F') => { self.y = (self.y - n).max(self.top); self.x = 0; self.wrap_pending = false; }
            (0, b'G') | (0, b'`') => { self.x = (n - 1).max(0).min(self.cols - 1); self.wrap_pending = false; }
            (0, b'd') => { self.y = (n - 1).max(0).min(self.rows - 1); self.wrap_pending = false; }
            (0, b'H') | (0, b'f') => {
                self.y = (self.param(0, 1) as i32 - 1).max(0).min(self.rows - 1);
                self.x = (self.param(1, 1) as i32 - 1).max(0).min(self.cols - 1);
                self.wrap_pending = false;
            }
            (0, b'J') => self.erase_display(self.param(0, 0)),
            (0, b'K') => self.erase_line(self.param(0, 0)),
            (0, b'L') => {
                if self.y >= self.top && self.y <= self.bottom {
                    let blank = self.blank_attr();
                    unsafe { console_scroll_rows(self.y, self.bottom, -n, blank); }
                    self.x = 0;
                }
            }
            (0, b'M') => {
                if self.y >= self.top && self.y <= self.bottom {
                    let blank = self.blank_attr();
                    unsafe { console_scroll_rows(self.y, self.bottom, n, blank); }
                    self.x = 0;
                }
            }
            (0, b'@') => self.insert_chars(n),
            (0, b'P') => self.delete_chars(n),
            (0, b'X') => {
                let blank = self.blank_attr();
                unsafe { console_fill_row(self.y, self.x, (self.x + n).min(self.cols), blank); }
            }
            (0, b'S') => self.scroll_up(n),
            (0, b'T') => self.scroll_down(n),
            (0, b'r') => {
                let top = self.param(0, 1) as i32 - 1;
                let bottom = self.param(1, self.rows as u32) as i32 - 1;
                if top < bottom && bottom < self.rows {
                    self.top = top;
                    self.bottom = bottom;
                } else {
                    self.top = 0;
                    self.bottom = self.rows - 1;
                }
                self.x = 0;
                self.y = 0;
                self.wrap_pending = false;
            }
            (0, b'm') => self.sgr(),
            (0, b'n') => {
                match self.param(0, 0) {
                    5 => self.reply(b"\x1b[0n"),
                    6 => {
                        let mut buf = [0u8; 16];
                        let mut len = 0;
                        buf[len] = 0x1B; len += 1;
                        buf[len] = b'['; len += 1;
                        len += write_dec(&mut buf[len..], (self.y + 1) as u32);
                        buf[len] = b';'; len += 1;
                        len += write_dec(&mut buf[len..], (self.x + 1) as u32);
                        buf[len] = b'R'; len += 1;
                        self.reply(&buf[..len]);
                    }
                    _ => {}
                }
            }
            (0, b'c') => self.reply(b"\x1b[?1;2c"),
            (b'>', b'c') => self.reply(b"\x1b[>0;0;0c"),
            (0, b's') => self.save_cursor(),
            (0, b'u') => self.restore_cursor(),
            _ => {}
        }
    }

    fn reply(&mut self, data: &[u8]) {
        for &b in data {
            if self.replies_len < self.replies.len() {
                self.replies[self.replies_len] = b;
                self.replies_len += 1;
            }
        }
    }

    fn sgr(&mut self) {
        let count = self.nparams.max(1);
        let mut i = 0;
        while i < count {
            let p = if i < self.nparams { self.params[i] } else { 0 };
            match p {
                0 => self.attr = ATTR_DEFAULT,
                1 => self.attr.bold = true,
                22 => self.attr.bold = false,
                7 => self.attr.reverse = true,
                27 => self.attr.reverse = false,
                30..=37 => self.attr.fg = (p - 30) as u8,
                39 => self.attr.fg = COLOR_DEFAULT,
                40..=47 => self.attr.bg = (p - 40) as u8,
                49 => self.attr.bg = COLOR_DEFAULT,
                90..=97 => self.attr.fg = (p - 90 + 8) as u8,
                100..=107 => self.attr.bg = (p - 100) as u8,
                38 | 48 => {
                    // 38;5;n or 38;2;r;g;b
                    let mode = if i + 1 < self.nparams { self.params[i + 1] } else { 0 };
                    let color = if mode == 5 && i + 2 < self.nparams {
                        let c = xterm256_to_ansi(self.params[i + 2]);
                        i += 2;
                        Some(c)
                    } else if mode == 2 && i + 4 < self.nparams {
                        let c = rgb_to_ansi(self.params[i + 2], self.params[i + 3], self.params[i + 4]);
                        i += 4;
                        Some(c)
                    } else {
                        None
                    };
                    if let Some(c) = color {
                        if p == 38 { self.attr.fg = c; } else { self.attr.bg = c & 7; }
                    }
                }
                _ => {} // dim, italic, underline, blink, conceal: not representable
            }
            i += 1;
        }
    }

    fn erase_display(&mut self, mode: u32) {
        let blank = self.blank_attr();
        let (cols, rows, x, y) = (self.cols, self.rows, self.x, self.y);
        unsafe {
            match mode {
                0 => {
                    console_fill_row(y, x, cols, blank);
                    for row in (y + 1)..rows { console_fill_row(row, 0, cols, blank); }
                }
                1 => {
                    for row in 0..y { console_fill_row(row, 0, cols, blank); }
                    console_fill_row(y, 0, x + 1, blank);
                }
                2 | 3 => {
                    for row in 0..rows { console_fill_row(row, 0, cols, blank); }
                }
                _ => {}
            }
        }
    }

    fn erase_line(&mut self, mode: u32) {
        let blank = self.blank_attr();
        unsafe {
            match mode {
                0 => console_fill_row(self.y, self.x, self.cols, blank),
                1 => console_fill_row(self.y, 0, self.x + 1, blank),
                2 => console_fill_row(self.y, 0, self.cols, blank),
                _ => {}
            }
        }
    }

    fn insert_chars(&mut self, n: i32) {
        let n = n.min(self.cols - self.x);
        unsafe {
            let mut col = self.cols - 1;
            while col >= self.x + n {
                let cell = console_get_cell(col - n, self.y);
                console_put_cell(col, self.y, cell as u8, (cell >> 8) as u8);
                col -= 1;
            }
            console_fill_row(self.y, self.x, self.x + n, self.blank_attr());
        }
        self.wrap_pending = false;
    }

    fn delete_chars(&mut self, n: i32) {
        let n = n.min(self.cols - self.x);
        unsafe {
            for col in self.x..(self.cols - n) {
                let cell = console_get_cell(col + n, self.y);
                console_put_cell(col, self.y, cell as u8, (cell >> 8) as u8);
            }
            console_fill_row(self.y, self.cols - n, self.cols, self.blank_attr());
        }
        self.wrap_pending = false;
    }

    fn save_cursor(&mut self) {
        self.saved_x = self.x;
        self.saved_y = self.y;
        self.saved_attr = self.attr;
    }

    fn restore_cursor(&mut self) {
        self.x = self.saved_x.min(self.cols - 1);
        self.y = self.saved_y.min(self.rows - 1);
        self.attr = self.saved_attr;
        self.wrap_pending = false;
    }

    fn enter_alt_screen(&mut self) {
        if self.alt_active { return; }
        if self.alt_cells.is_null() {
            self.alt_cells = unsafe { calloc(MAX_COLS * MAX_ROWS, 2) as *mut u16 };
            if self.alt_cells.is_null() { return; }
        }
        let (cols, rows) = (self.cols, self.rows);
        for row in 0..rows {
            for col in 0..cols {
                let cell = unsafe { console_get_cell(col, row) };
                unsafe { *self.alt_cells.add((row * cols + col) as usize) = cell as u16; }
            }
        }
        self.alt_x = self.x;
        self.alt_y = self.y;
        self.alt_active = true;
        self.erase_display(2);
    }

    fn leave_alt_screen(&mut self) {
        if !self.alt_active { return; }
        self.alt_active = false;
        let (cols, rows) = (self.cols, self.rows);
        for row in 0..rows {
            for col in 0..cols {
                let cell = unsafe { *self.alt_cells.add((row * cols + col) as usize) };
                unsafe { console_put_cell(col, row, cell as u8, (cell >> 8) as u8); }
            }
        }
        self.x = self.alt_x;
        self.y = self.alt_y;
        self.wrap_pending = false;
    }

    fn write_bytes(&mut self, data: &[u8], is_error: bool) {
        let pointer = self.pointer_shown;
        self.hide_pointer();
        self.sync_cursor_from_console();
        self.error_output = is_error;
        let opost = self.termios.oflag & OPOST != 0;
        for &b in data {
            if opost || b != b'\n' {
                self.output_byte(b);
            } else {
                // Without OPOST a newline only moves down.
                if self.state == State::Ground && self.utf8_need == 0 {
                    self.line_feed();
                } else {
                    self.output_byte(b);
                }
            }
        }
        self.error_output = false;
        self.publish_cursor();
        if pointer || self.mouse_mode != 0 { self.show_pointer(); }
    }

    // ------------------------------------------------------------------ mouse

    /// The text-mode pointer is the cell under it with colours swapped.
    fn show_pointer(&mut self) {
        if self.mouse_mode == 0 || self.pointer_shown { return; }
        let (x, y) = (self.mouse_cx, self.mouse_cy);
        let cell = unsafe { console_get_cell(x, y) };
        self.pointer_saved = cell;
        let attr = (cell >> 8) as u8;
        let swapped = ((attr & 0x07) << 4) | ((attr >> 4) & 0x07) | (attr & 0x08);
        unsafe { console_put_cell(x, y, cell as u8, swapped); }
        self.pointer_shown = true;
    }

    fn hide_pointer(&mut self) {
        if !self.pointer_shown { return; }
        let cell = self.pointer_saved;
        unsafe { console_put_cell(self.mouse_cx, self.mouse_cy, cell as u8, (cell >> 8) as u8); }
        self.pointer_shown = false;
    }

    /// Queues one xterm mouse report. `code`: 0 left, 1 middle, 2 right,
    /// 3 release (X10), +32 motion, 64/65 wheel up/down.
    fn mouse_report(&mut self, code: u32, button: u32, press: bool) {
        let (x, y) = (self.mouse_cx as u32 + 1, self.mouse_cy as u32 + 1);
        let mut buf = [0u8; 32];
        let mut n = 0;
        buf[n] = 0x1B; n += 1;
        buf[n] = b'['; n += 1;
        if self.mouse_sgr {
            buf[n] = b'<'; n += 1;
            n += write_dec(&mut buf[n..], if press { code } else { button });
            buf[n] = b';'; n += 1;
            n += write_dec(&mut buf[n..], x);
            buf[n] = b';'; n += 1;
            n += write_dec(&mut buf[n..], y);
            buf[n] = if press { b'M' } else { b'm' }; n += 1;
        } else {
            buf[n] = b'M'; n += 1;
            buf[n] = (32 + if press { code } else { 3 }).min(255) as u8; n += 1;
            buf[n] = (32 + x).min(255) as u8; n += 1;
            buf[n] = (32 + y).min(255) as u8; n += 1;
        }
        for i in 0..n {
            let b = buf[i];
            self.queue_push(b as u16);
        }
    }

    fn pump_mouse(&mut self) {
        if self.mouse_mode == 0 { return; }
        let mut m = MouseState { x: 0, y: 0, buttons: 0, wheel: 0 };
        let (w, h) = (self.cols * 8, self.rows * 16);
        if unsafe { terminal_mouse_poll(&mut m, w, h) } != 0 { return; }
        let (cx, cy) = ((m.x / 8).min(self.cols - 1), (m.y / 16).min(self.rows - 1));
        // xterm button numbers for our bits (left, right, middle)
        const BUTTONS: [(i32, u32); 3] = [(1, 0), (2, 2), (4, 1)];
        if cx != self.mouse_cx || cy != self.mouse_cy {
            self.hide_pointer();
            self.mouse_cx = cx;
            self.mouse_cy = cy;
            self.show_pointer();
            let held = BUTTONS.iter().find(|&&(bit, _)| self.mouse_buttons & bit != 0).map(|&(_, b)| b);
            match held {
                Some(b) if self.mouse_mode >= 1002 => self.mouse_report(32 + b, b, true),
                None if self.mouse_mode == 1003 => self.mouse_report(32 + 3, 3, true),
                _ => {}
            }
        }
        for &(bit, b) in BUTTONS.iter() {
            let was = self.mouse_buttons & bit != 0;
            let now = m.buttons & bit != 0;
            if was != now { self.mouse_report(b, b, now); }
        }
        self.mouse_buttons = m.buttons;
        let mut wheel = m.wheel;
        while wheel < 0 { self.mouse_report(64, 64, true); wheel += 1; }
        while wheel > 0 { self.mouse_report(65, 65, true); wheel -= 1; }
    }

    // ------------------------------------------------------------------ input

    fn queue_push(&mut self, v: u16) -> bool {
        if self.q_len >= INPUT_CAP { return false; }
        let at = (self.q_head + self.q_len) % INPUT_CAP;
        self.queue[at] = v;
        self.q_len += 1;
        true
    }

    fn queue_pop(&mut self) -> Option<u16> {
        if self.q_len == 0 { return None; }
        let v = self.queue[self.q_head];
        self.q_head = (self.q_head + 1) % INPUT_CAP;
        self.q_len -= 1;
        Some(v)
    }

    fn canonical(&self) -> bool {
        self.termios.lflag & ICANON != 0
    }

    fn echo_on(&self) -> bool {
        self.termios.lflag & ECHO != 0
    }

    /// Echoes one input byte; returns the number of columns it used.
    fn echo_byte(&mut self, b: u8) -> u8 {
        let ctl = (b < 0x20 && b != b'\t' && b != b'\n') || b == 0x7F;
        if ctl && self.termios.lflag & ECHOCTL != 0 {
            let caret = [b'^', b ^ 0x40];
            self.write_bytes(&caret, false);
            2
        } else {
            let before = self.x;
            self.write_bytes(&[b], false);
            if b == b'\t' { (self.x - before).max(1) as u8 } else { 1 }
        }
    }

    fn erase_columns(&mut self, columns: u8) {
        for _ in 0..columns {
            self.write_bytes(b"\x08 \x08", false);
        }
    }

    fn erase_last(&mut self) -> bool {
        if self.edit_len == 0 { return false; }
        self.edit_len -= 1;
        if self.echo_on() && self.termios.lflag & ECHOE != 0 {
            let cols = self.edit_columns[self.edit_len];
            self.erase_columns(cols);
        }
        true
    }

    fn commit_line(&mut self, eof: bool) {
        for i in 0..self.edit_len {
            let b = self.edit[i];
            if !self.queue_push(b as u16) { break; }
        }
        if eof {
            self.queue_push(0x100);
        }
        self.edit_len = 0;
        self.lines += 1;
    }

    /// Runs one byte of keyboard input through the line discipline.
    fn input_byte(&mut self, mut b: u8) {
        let t = self.termios;
        if self.literal_next {
            self.literal_next = false;
            self.add_to_line(b);
            return;
        }
        if t.iflag & ISTRIP != 0 { b &= 0x7F; }
        if b == b'\r' {
            if t.iflag & IGNCR != 0 { return; }
            if t.iflag & ICRNL != 0 { b = b'\n'; }
        } else if b == b'\n' && t.iflag & INLCR != 0 {
            b = b'\r';
        }

        if t.lflag & ISIG != 0 {
            let vintr = t.cc[VINTR];
            let vquit = t.cc[VQUIT];
            if (vintr != 0 && b == vintr) || (vquit != 0 && b == vquit) {
                if t.lflag & NOFLSH == 0 {
                    self.flush_input();
                }
                if self.echo_on() {
                    self.echo_byte(b);
                    self.write_bytes(b"\n", false);
                }
                self.interrupt = true;
                return;
            }
            if t.cc[VSUSP] != 0 && b == t.cc[VSUSP] {
                return; // no job control
            }
        }

        if !self.canonical() {
            if self.queue_push(b as u16) && self.echo_on() {
                self.echo_byte(b);
            }
            return;
        }

        let iexten = t.lflag & IEXTEN != 0;
        if b == t.cc[VERASE] || b == 0x08 {
            self.erase_last();
        } else if b == t.cc[VKILL] && b != 0 {
            if self.echo_on() && t.lflag & (ECHOK | ECHOKE) != 0 {
                while self.erase_last() {}
            } else {
                self.edit_len = 0;
                if self.echo_on() && t.lflag & ECHOK != 0 { self.write_bytes(b"\n", false); }
            }
        } else if iexten && b == t.cc[VWERASE] && b != 0 {
            while self.edit_len > 0 && self.edit[self.edit_len - 1] == b' ' { self.erase_last(); }
            while self.edit_len > 0 && self.edit[self.edit_len - 1] != b' ' { self.erase_last(); }
        } else if iexten && b == t.cc[VLNEXT] && b != 0 {
            self.literal_next = true;
        } else if iexten && b == t.cc[VREPRINT] && b != 0 {
            if self.echo_on() {
                self.echo_byte(b);
                self.write_bytes(b"\n", false);
                for i in 0..self.edit_len {
                    let c = self.edit[i];
                    self.echo_byte(c);
                }
            }
        } else if b == t.cc[VEOF] && b != 0 {
            self.commit_line(true);
        } else if b == b'\n' || (b != 0 && (b == t.cc[VEOL] || b == t.cc[VEOL2])) {
            if self.edit_len < self.edit.len() {
                self.edit[self.edit_len] = b;
                self.edit_len += 1;
            }
            if self.echo_on() || (b == b'\n' && t.lflag & ECHONL != 0) {
                self.write_bytes(b"\n", false);
            }
            self.commit_line(false);
        } else {
            self.add_to_line(b);
        }
    }

    fn add_to_line(&mut self, b: u8) {
        if !self.canonical() {
            if self.queue_push(b as u16) && self.echo_on() { self.echo_byte(b); }
            return;
        }
        // Keep one byte free for the newline that ends the line.
        if self.edit_len + 1 >= self.edit.len() { return; }
        let cols = if self.echo_on() { self.echo_byte(b) } else { 1 };
        self.edit[self.edit_len] = b;
        self.edit_columns[self.edit_len] = cols;
        self.edit_len += 1;
    }

    /// Translates one key event into the bytes a VT/xterm terminal sends.
    fn key_bytes(&self, event: i32, out: &mut [u8; 16]) -> usize {
        let key = (event & 0xFF) as u8;
        let mods = (event as u32) >> 8;
        let shift = mods & MOD_SHIFT != 0;
        let alt = mods & MOD_ALT != 0;
        let ctrl = mods & MOD_CTRL != 0;
        let modifier = 1 + (shift as u32) + 2 * (alt as u32) + 4 * (ctrl as u32);
        let mut n = 0;

        if key < 0x80 {
            if alt { out[n] = 0x1B; n += 1; }
            out[n] = match key {
                b'\n' if !ctrl => b'\r',
                0x08 if !ctrl => 0x7F,
                k => k,
            };
            return n + 1;
        }

        // CSI <code> ; <modifier> <final>, or SS3 <final> for unmodified F1-F4
        // and application cursor keys.
        let (final_byte, code, ss3_ok): (u8, u32, bool) = match key {
            KEY_UP => (b'A', 1, true),
            KEY_DOWN => (b'B', 1, true),
            KEY_RIGHT => (b'C', 1, true),
            KEY_LEFT => (b'D', 1, true),
            KEY_HOME => (b'H', 1, true),
            KEY_END => (b'F', 1, true),
            KEY_KP5 => (b'E', 1, false),
            KEY_INSERT => (b'~', 2, false),
            KEY_DELETE => (b'~', 3, false),
            KEY_PAGEUP => (b'~', 5, false),
            KEY_PAGEDOWN => (b'~', 6, false),
            KEY_BACKTAB => (b'Z', 1, false),
            KEY_MENU => (b'~', 29, false),
            k if k >= KEY_F1 && k <= KEY_F12 => {
                const F: [(u8, u32); 12] = [
                    (b'P', 1), (b'Q', 1), (b'R', 1), (b'S', 1), (b'~', 15), (b'~', 17),
                    (b'~', 18), (b'~', 19), (b'~', 20), (b'~', 21), (b'~', 23), (b'~', 24),
                ];
                let (f, c) = F[(k - KEY_F1) as usize];
                (f, c, f != b'~')
            }
            _ => return 0,
        };

        let is_fkey = key >= KEY_F1 && key <= KEY_F12;
        let cursor_key = matches!(key, KEY_UP | KEY_DOWN | KEY_RIGHT | KEY_LEFT | KEY_HOME | KEY_END);
        out[n] = 0x1B; n += 1;
        if key == KEY_BACKTAB {
            out[n] = b'['; out[n + 1] = b'Z';
            return n + 2;
        }
        if modifier == 1 && ss3_ok && (is_fkey || (cursor_key && self.app_cursor_keys)) {
            out[n] = b'O'; out[n + 1] = final_byte;
            return n + 2;
        }
        out[n] = b'['; n += 1;
        if final_byte == b'~' || modifier > 1 {
            n += write_dec(&mut out[n..], code);
        }
        if modifier > 1 {
            out[n] = b';'; n += 1;
            n += write_dec(&mut out[n..], modifier);
        }
        out[n] = final_byte;
        n + 1
    }

    /// Moves terminal reports and pending key presses into the input queue.
    fn pump(&mut self) {
        self.pump_mouse();
        if self.replies_len > 0 {
            let len = self.replies_len;
            self.replies_len = 0;
            for i in 0..len {
                let b = self.replies[i];
                self.queue_push(b as u16);
            }
        }
        loop {
            let event = unsafe { keyboard_try_get_key() };
            if event < 0 { break; }
            let mut bytes = [0u8; 16];
            let n = self.key_bytes(event, &mut bytes);
            for i in 0..n {
                self.input_byte(bytes[i]);
            }
        }
    }

    fn readable(&self) -> bool {
        if self.interrupt { return true; }
        if self.canonical() { self.lines > 0 } else { self.q_len > 0 }
    }

    /// Bytes read() would return without blocking (FIONREAD).
    fn available(&self) -> usize {
        if self.canonical() && self.lines == 0 { return 0; }
        let mut n = 0;
        for i in 0..self.q_len {
            if self.queue[(self.q_head + i) % INPUT_CAP] < 0x100 { n += 1; }
        }
        n
    }

    fn copy_out(&mut self, buf: &mut [u8]) -> usize {
        let mut n = 0;
        while n < buf.len() {
            let v = match self.queue_pop() { Some(v) => v, None => break };
            if v == 0x100 {
                // VEOF delimiter: ends this read; on its own it is end of file.
                if self.lines > 0 { self.lines -= 1; }
                return n;
            }
            buf[n] = v as u8;
            n += 1;
            if self.canonical() && v == b'\n' as u16 {
                if self.lines > 0 { self.lines -= 1; }
                // A VEOF that ended the same line belongs to it.
                return n;
            }
        }
        n
    }
}

fn write_dec(out: &mut [u8], mut v: u32) -> usize {
    let mut digits = [0u8; 10];
    let mut n = 0;
    loop {
        digits[n] = b'0' + (v % 10) as u8;
        n += 1;
        v /= 10;
        if v == 0 { break; }
    }
    for i in 0..n {
        out[i] = digits[n - 1 - i];
    }
    n
}

fn decode_utf8(bytes: &[u8]) -> Option<u32> {
    let cp = match bytes.len() {
        2 => ((bytes[0] as u32 & 0x1F) << 6) | (bytes[1] as u32 & 0x3F),
        3 => ((bytes[0] as u32 & 0x0F) << 12) | ((bytes[1] as u32 & 0x3F) << 6) | (bytes[2] as u32 & 0x3F),
        4 => ((bytes[0] as u32 & 0x07) << 18) | ((bytes[1] as u32 & 0x3F) << 12)
             | ((bytes[2] as u32 & 0x3F) << 6) | (bytes[3] as u32 & 0x3F),
        _ => return None,
    };
    let min = match bytes.len() { 2 => 0x80, 3 => 0x800, _ => 0x10000 };
    if cp < min || cp > 0x10FFFF || (0xD800..=0xDFFF).contains(&cp) { None } else { Some(cp) }
}

/// DEC Special Graphics (ESC ( 0) to the VGA code page.
fn dec_graphics(c: u8) -> u8 {
    match c {
        b'`' => 0x04, b'a' => 0xB1, b'f' => 0xF8, b'g' => 0xF1, b'h' => 0xB0,
        b'j' => 0xD9, b'k' => 0xBF, b'l' => 0xDA, b'm' => 0xC0, b'n' => 0xC5,
        b'o' | b'p' | b'q' | b'r' | b's' => 0xC4,
        b't' => 0xC3, b'u' => 0xB4, b'v' => 0xC1, b'w' => 0xC2, b'x' => 0xB3,
        b'y' => 0xF3, b'z' => 0xF2, b'{' => 0xE3, b'|' => 0xD8, b'}' => 0x9C, b'~' => 0xFA,
        _ => c,
    }
}

/// Latin-1 0xA0-0xFF to the VGA code page (0 = no equivalent).
const LATIN1_CP437: [u8; 96] = [
    0xFF, 0xAD, 0x9B, 0x9C, 0x00, 0x9D, 0x7C, 0x15, 0x22, 0x63, 0xA6, 0xAE, 0xAA, 0x2D, 0x52, 0x00,
    0xF8, 0xF1, 0xFD, 0x00, 0x27, 0xE6, 0x14, 0xFA, 0x2C, 0x00, 0xA7, 0xAF, 0xAC, 0xAB, 0x00, 0xA8,
    0x41, 0x41, 0x41, 0x41, 0x8E, 0x8F, 0x92, 0x80, 0x45, 0x90, 0x45, 0x45, 0x49, 0x49, 0x49, 0x49,
    0x44, 0xA5, 0x4F, 0x4F, 0x4F, 0x4F, 0x99, 0x78, 0x4F, 0x55, 0x55, 0x55, 0x9A, 0x59, 0x00, 0xE1,
    0x85, 0xA0, 0x83, 0x61, 0x84, 0x86, 0x91, 0x87, 0x8A, 0x82, 0x88, 0x89, 0x8D, 0xA1, 0x8C, 0x8B,
    0x00, 0xA4, 0x95, 0xA2, 0x93, 0x6F, 0x94, 0xF6, 0x00, 0x97, 0xA3, 0x96, 0x81, 0x79, 0x00, 0x98,
];

fn unicode_to_cp437(cp: u32) -> u8 {
    if (0xA0..=0xFF).contains(&cp) {
        let c = LATIN1_CP437[(cp - 0xA0) as usize];
        return if c == 0 { b'?' } else { c };
    }
    match cp {
        0x2500 | 0x2501 => 0xC4, 0x2502 | 0x2503 => 0xB3,
        0x250C | 0x250F | 0x256D => 0xDA, 0x2510 | 0x2513 | 0x256E => 0xBF,
        0x2514 | 0x2517 | 0x2570 => 0xC0, 0x2518 | 0x251B | 0x256F => 0xD9,
        0x251C | 0x2523 => 0xC3, 0x2524 | 0x252B => 0xB4, 0x252C | 0x2533 => 0xC2,
        0x2534 | 0x253B => 0xC1, 0x253C | 0x254B => 0xC5,
        0x2550 => 0xCD, 0x2551 => 0xBA, 0x2552 => 0xD5, 0x2553 => 0xD6, 0x2554 => 0xC9,
        0x2555 => 0xB8, 0x2556 => 0xB7, 0x2557 => 0xBB, 0x2558 => 0xD4, 0x2559 => 0xD3,
        0x255A => 0xC8, 0x255B => 0xBE, 0x255C => 0xBD, 0x255D => 0xBC, 0x255E => 0xC6,
        0x255F => 0xC7, 0x2560 => 0xCC, 0x2561 => 0xB5, 0x2562 => 0xB6, 0x2563 => 0xB9,
        0x2564 => 0xD1, 0x2565 => 0xD2, 0x2566 => 0xCB, 0x2567 => 0xCF, 0x2568 => 0xD0,
        0x2569 => 0xCA, 0x256A => 0xD8, 0x256B => 0xD7, 0x256C => 0xCE,
        0x2580 => 0xDF, 0x2584 => 0xDC, 0x2588 => 0xDB, 0x258C => 0xDD, 0x2590 => 0xDE,
        0x2591 => 0xB0, 0x2592 => 0xB1, 0x2593 => 0xB2, 0x25A0 => 0xFE,
        0x25B2 => 0x1E, 0x25BA | 0x25B6 => 0x10, 0x25BC => 0x1F, 0x25C4 | 0x25C0 => 0x11,
        0x25CB => 0x09, 0x25D8 => 0x08, 0x25D9 => 0x0A, 0x263A => 0x01, 0x263B => 0x02,
        0x2665 => 0x03, 0x2666 => 0x04, 0x2663 => 0x05, 0x2660 => 0x06, 0x2022 => 0x07,
        0x2190 => 0x1B, 0x2191 => 0x18, 0x2192 => 0x1A, 0x2193 => 0x19, 0x2194 => 0x1D,
        0x2195 => 0x12, 0x221A => 0xFB, 0x221E => 0xEC, 0x2229 => 0xEF, 0x2248 => 0xF7,
        0x2261 => 0xF0, 0x2264 => 0xF3, 0x2265 => 0xF2, 0x2219 => 0xF9, 0x00B7 => 0xFA,
        0x03B1 => 0xE0, 0x03B2 => 0xE1, 0x0393 => 0xE2, 0x03C0 => 0xE3, 0x03A3 => 0xE4,
        0x03C3 => 0xE5, 0x03BC => 0xE6, 0x03C4 => 0xE7, 0x03A6 => 0xE8, 0x0398 => 0xE9,
        0x03A9 => 0xEA, 0x03B4 => 0xEB, 0x03C6 => 0xED, 0x03B5 => 0xEE, 0x0192 => 0x9F,
        0x20A7 => 0x9E, 0x2310 => 0xA9, 0x2320 => 0xF4, 0x2321 => 0xF5, 0x207F => 0xFC,
        0x2018 | 0x2019 | 0x201A | 0x2032 => b'\'',
        0x201C | 0x201D | 0x201E | 0x2033 => b'"',
        0x2010..=0x2015 | 0x2212 => b'-',
        0x2026 => b'.', 0x2039 => b'<', 0x203A => b'>', 0x20AC => b'E', 0x2122 => b'T',
        0x00A0 | 0x2000..=0x200A | 0x202F | 0x205F | 0x3000 => b' ',
        0x200B..=0x200F | 0xFEFF => 0, // zero-width: dropped below
        _ => b'?',
    }
}

fn xterm256_to_ansi(n: u32) -> u8 {
    match n {
        0..=15 => n as u8,
        16..=231 => {
            let v = n - 16;
            rgb_to_ansi((v / 36) * 51, ((v / 6) % 6) * 51, (v % 6) * 51)
        }
        _ => {
            let level = (n.min(255) - 232) * 10 + 8;
            rgb_to_ansi(level, level, level)
        }
    }
}

fn rgb_to_ansi(r: u32, g: u32, b: u32) -> u8 {
    let max = r.max(g).max(b);
    if max < 48 { return 0; }
    let threshold = max / 2;
    let mut c = 0u8;
    if r > threshold { c |= 1; }
    if g > threshold { c |= 2; }
    if b > threshold { c |= 4; }
    if c == 7 && max < 160 { return 8; } // grey
    if c == 0 { c = 7; }
    if max > 200 && c != 7 { c |= 8; }
    if c == 7 && max > 220 { c = 15; }
    c
}

// ---------------------------------------------------------------------------
// Kernel callbacks
// ---------------------------------------------------------------------------

extern "C" fn term_write(data: *const u8, length: u32, is_error: i32) -> i32 {
    if data.is_null() { return 0; }
    let bytes = unsafe { core::slice::from_raw_parts(data, length as usize) };
    without_interrupts(|| unsafe {
        let t = term();
        t.write_bytes(bytes, is_error != 0);
    });
    length as i32
}

extern "C" fn term_read(buffer: *mut u8, length: u32, nonblock: i32) -> i32 {
    if buffer.is_null() { return -14; }
    if length == 0 { return 0; }
    let buf = unsafe { core::slice::from_raw_parts_mut(buffer, length as usize) };
    let started = unsafe { idt_get_millis() };
    let mut last_byte_at = started;
    let mut got = 0usize;
    loop {
        let (done, result) = without_interrupts(|| unsafe {
            let t = term();
            t.pump();
            if t.interrupt {
                t.interrupt = false;
                return (true, READ_INTERRUPT);
            }
            if t.canonical() {
                if t.lines > 0 {
                    return (true, t.copy_out(buf) as i32);
                }
                if nonblock != 0 { return (true, -EAGAIN); }
                return (false, 0);
            }
            // Non-canonical: VMIN / VTIME.
            let vmin = t.termios.cc[VMIN] as usize;
            let vtime_ms = t.termios.cc[VTIME] as u32 * 100;
            if t.q_len > 0 {
                let n = t.copy_out(&mut buf[got..]);
                if n > 0 { last_byte_at = idt_get_millis(); }
                got += n;
            }
            let now = idt_get_millis();
            if got >= buf.len() || (vmin > 0 && got >= vmin) || (vmin == 0 && got > 0) {
                return (true, got as i32);
            }
            if nonblock != 0 || (vmin == 0 && vtime_ms == 0) {
                return (true, if got > 0 { got as i32 } else if nonblock != 0 { -EAGAIN } else { 0 });
            }
            if vtime_ms > 0 {
                if vmin == 0 && now.wrapping_sub(started) >= vtime_ms {
                    return (true, got as i32);
                }
                if vmin > 0 && got > 0 && now.wrapping_sub(last_byte_at) >= vtime_ms {
                    return (true, got as i32);
                }
            }
            (false, 0)
        });
        if done { return result; }
        unsafe { sched_sleep_ms(5); }
    }
}

extern "C" fn term_poll_in() -> i32 {
    without_interrupts(|| unsafe {
        let t = term();
        t.pump();
        t.readable() as i32
    })
}

extern "C" fn term_ioctl(request: u32, arg: *mut u8) -> i32 {
    without_interrupts(|| unsafe {
        let t = term();
        match request {
            TCGETS => {
                core::ptr::write_unaligned(arg as *mut Termios, t.termios);
                0
            }
            TCSETS | TCSETSW | TCSETSF => {
                let new = core::ptr::read_unaligned(arg as *const Termios);
                let was_canonical = t.canonical();
                if request == TCSETSF {
                    t.flush_input();
                }
                t.termios = new;
                if was_canonical && !t.canonical() {
                    // Text typed so far becomes raw input.
                    for i in 0..t.edit_len {
                        let b = t.edit[i];
                        t.queue_push(b as u16);
                    }
                    t.edit_len = 0;
                    t.lines = 0;
                } else if !was_canonical && t.canonical() {
                    t.lines = 0;
                    for i in 0..t.q_len {
                        let v = t.queue[(t.q_head + i) % INPUT_CAP];
                        if v == b'\n' as u16 || v == 0x100 { t.lines += 1; }
                    }
                }
                keyboard_irq_set_interrupt_key((t.termios.lflag & ISIG != 0) as i32);
                0
            }
            TIOCGWINSZ => {
                let ws: [u16; 4] = [t.rows as u16, t.cols as u16, (t.cols * 8) as u16, (t.rows * 16) as u16];
                core::ptr::write_unaligned(arg as *mut [u16; 4], ws);
                0
            }
            TIOCSWINSZ => 0, // fixed-size console
            FIONREAD => {
                t.pump();
                core::ptr::write_unaligned(arg as *mut i32, t.available() as i32);
                0
            }
            TCFLSH => {
                let which = arg as usize;
                if which == 0 || which == 2 { t.flush_input(); }
                if which > 2 { -EINVAL } else { 0 }
            }
            TCSBRK | TCXONC => 0,
            _ => -ENOTTY,
        }
    })
}

extern "C" fn term_program_reset() {
    without_interrupts(|| unsafe {
        let t = term();
        t.sync_cursor_from_console();
        t.reset_output();
        t.termios = default_termios();
        t.flush_input();
        t.publish_cursor();
    });
}
