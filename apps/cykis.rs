//! CYKIS: a falling-blocks game for the CykOS text console, drawn with the
//! 640x480 VGA graphics API. The desktop version is cykiswin
//! (desktop/cykis); both play by the same rules and share the high-score
//! file, $HOME/.cykis_scores ("score lines level" lines, best first).
//!
//! Keys: A/D or Left/Right move (held keys repeat at the keyboard's rate),
//! W or Up turns clockwise, Z counter-clockwise, S or Down drops one row,
//! Space drops at once, C holds the piece, P pauses, M turns the sound off
//! and on, Q quits. After a game, Enter plays again and Q quits.

#![no_std]
#![no_main]

use core::panic::PanicInfo;

mod cykos;
use cykos::*;

const BOARD_W: usize = 10;
const BOARD_H: usize = 20;
const HIDDEN: usize = 2; // rows above the board where pieces appear
const ROWS: usize = BOARD_H + HIDDEN;
const QUEUE: usize = 3;
const FRAME_MS: u32 = 20;
const LOCK_DELAY_MS: u32 = 500;
const MAX_LOCK_RESETS: u8 = 15;
const CLEAR_FLASH_MS: u32 = 200;
const LINES_PER_LEVEL: u32 = 10;
const SCORES_KEPT: usize = 10;

const BOARD_X: i16 = 38;
const BOARD_Y: i16 = 24;
const CELL_W: i16 = 26;
const CELL_H: i16 = 21;
const GRID_COLOR: u8 = 8;
const BOARD_COLOR: u8 = 0;
const PANEL_X: i16 = 330;

// Four rotations of each piece (I, J, L, O, S, T, Z) as 4x4 masks, the high
// bit the top left cell.
static PIECES: [[u16; 4]; 7] = [
    [0x0F00, 0x2222, 0x00F0, 0x4444],
    [0x8E00, 0x6440, 0x0E20, 0x44C0],
    [0x2E00, 0x4460, 0x0E80, 0xC440],
    [0x6600, 0x6600, 0x6600, 0x6600],
    [0x6C00, 0x4620, 0x06C0, 0x8C40],
    [0x4E00, 0x4640, 0x0E40, 0x4C40],
    [0xC600, 0x2640, 0x0C60, 0x4C80],
];
const PIECE_I: usize = 0;
const PIECE_O: usize = 3;

// Standard VGA palette indices: cyan, blue, brown, yellow, green, magenta, red.
static PIECE_COLORS: [u8; 7] = [11, 1, 6, 14, 2, 13, 4];

// Wall kicks of the Super Rotation System, [from][0 clockwise, 1 counter-
// clockwise][test] as (x right, y down); the same tables as desktop/cykis.
static KICKS: [[[(i8, i8); 5]; 2]; 4] = [
    [[(0, 0), (-1, 0), (-1, -1), (0, 2), (-1, 2)], [(0, 0), (1, 0), (1, -1), (0, 2), (1, 2)]],
    [[(0, 0), (1, 0), (1, 1), (0, -2), (1, -2)], [(0, 0), (1, 0), (1, 1), (0, -2), (1, -2)]],
    [[(0, 0), (1, 0), (1, -1), (0, 2), (1, 2)], [(0, 0), (-1, 0), (-1, -1), (0, 2), (-1, 2)]],
    [[(0, 0), (-1, 0), (-1, 1), (0, -2), (-1, -2)], [(0, 0), (-1, 0), (-1, 1), (0, -2), (-1, -2)]],
];
static KICKS_I: [[[(i8, i8); 5]; 2]; 4] = [
    [[(0, 0), (-2, 0), (1, 0), (-2, 1), (1, -2)], [(0, 0), (-1, 0), (2, 0), (-1, -2), (2, 1)]],
    [[(0, 0), (-1, 0), (2, 0), (-1, -2), (2, 1)], [(0, 0), (2, 0), (-1, 0), (2, -1), (-1, 2)]],
    [[(0, 0), (2, 0), (-1, 0), (2, -1), (-1, 2)], [(0, 0), (1, 0), (-2, 0), (1, 2), (-2, -1)]],
    [[(0, 0), (1, 0), (-2, 0), (1, 2), (-2, -1)], [(0, 0), (-2, 0), (1, 0), (-2, 1), (1, -2)]],
];

static LINE_POINTS: [u32; 5] = [0, 100, 300, 500, 800];
// Milliseconds a row at levels 1-15; faster levels stay at the last.
static GRAVITY: [u32; 15] = [1000, 793, 618, 473, 355, 262, 190, 135, 94, 64, 43, 28, 18, 11, 7];

fn piece_has_cell(piece: usize, rot: usize, row: usize, col: usize) -> bool {
    (PIECES[piece][rot & 3] & (1 << (15 - (row * 4 + col)))) != 0
}

// ---- Randomness: a shuffled bag of all seven pieces ----------------------

struct PieceBag {
    pieces: [u8; 7],
    cursor: usize,
    state: u32,
}

impl PieceBag {
    fn new() -> Self {
        let low: u32;
        let high: u32;
        unsafe {
            core::arch::asm!("rdtsc", out("eax") low, out("edx") high,
                             options(nomem, nostack, preserves_flags));
        }
        let seed = low ^ high.rotate_left(13) ^ 0x9E3779B9;
        Self { pieces: [0; 7], cursor: 7, state: if seed == 0 { 0xA341316C } else { seed } }
    }

    fn random(&mut self) -> u32 {
        let mut x = self.state; // xorshift32, never zero
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        self.state = x;
        x
    }

    fn next(&mut self) -> usize {
        if self.cursor >= 7 {
            for i in 0..7 { self.pieces[i] = i as u8; }
            for i in (1..7).rev() {
                let j = (self.random() % (i as u32 + 1)) as usize;
                self.pieces.swap(i, j);
            }
            self.cursor = 0;
        }
        let piece = self.pieces[self.cursor] as usize;
        self.cursor += 1;
        piece
    }
}

// ---- Sound effects: notes played over the next frames, without waiting ----

struct Sound {
    notes: [(u16, u16); 6],
    count: usize,
    index: usize,
    left_ms: u32,
    on: bool,
}

impl Sound {
    fn play(&mut self, notes: &[(u16, u16)]) {
        if !self.on || notes.is_empty() { return; }
        let n = notes.len().min(self.notes.len());
        self.notes[..n].copy_from_slice(&notes[..n]);
        self.count = n;
        self.index = 0;
        self.left_ms = notes[0].1 as u32;
        sound_speaker(notes[0].0 as u32);
    }

    fn update(&mut self, ms: u32) {
        if self.index >= self.count { return; }
        if self.left_ms > ms { self.left_ms -= ms; return; }
        self.index += 1;
        if self.index >= self.count {
            sound_speaker(0);
            return;
        }
        self.left_ms = self.notes[self.index].1 as u32;
        sound_speaker(self.notes[self.index].0 as u32);
    }

    fn stop(&mut self) {
        self.count = 0;
        self.index = 0;
        sound_speaker(0);
    }
}

// ---- High scores ----------------------------------------------------------

#[derive(Clone, Copy)]
struct Score { score: u32, lines: u32, level: u32 }

struct Scores {
    list: [Score; SCORES_KEPT],
    count: usize,
    path: [u8; 128],
    path_len: usize,
}

fn parse_number(bytes: &[u8], at: &mut usize) -> Option<u32> {
    while *at < bytes.len() && (bytes[*at] == b' ' || bytes[*at] == b'\n' || bytes[*at] == b'\r') { *at += 1; }
    let start = *at;
    let mut value: u32 = 0;
    while *at < bytes.len() && bytes[*at].is_ascii_digit() {
        value = value.saturating_mul(10).saturating_add((bytes[*at] - b'0') as u32);
        *at += 1;
    }
    if *at == start { None } else { Some(value) }
}

fn format_number(mut value: u32, out: &mut [u8]) -> usize {
    let mut digits = [0u8; 10];
    let mut n = 0;
    loop {
        digits[n] = b'0' + (value % 10) as u8;
        n += 1;
        value /= 10;
        if value == 0 { break; }
    }
    for i in 0..n { out[i] = digits[n - 1 - i]; }
    n
}

impl Scores {
    /// The file is $HOME/.cykis_scores; `envp` is the program's environment.
    fn load(envp: *const *const u8) -> Self {
        let mut s = Self { list: [Score { score: 0, lines: 0, level: 0 }; SCORES_KEPT], count: 0,
                           path: [0; 128], path_len: 0 };
        let mut home: &[u8] = b"/";
        if !envp.is_null() {
            let mut i = 0;
            loop {
                let entry = unsafe { *envp.add(i) };
                if entry.is_null() { break; }
                let mut len = 0;
                while unsafe { *entry.add(len) } != 0 { len += 1; }
                let var = unsafe { core::slice::from_raw_parts(entry, len) };
                if var.len() > 5 && &var[..5] == b"HOME=" { home = &var[5..]; }
                i += 1;
            }
        }
        const NAME: &[u8] = b".cykis_scores";
        let slash = !home.ends_with(b"/");
        if home.len() + NAME.len() + 1 >= s.path.len() { home = b"/"; }
        s.path[..home.len()].copy_from_slice(home);
        let mut n = home.len();
        if slash && home != b"/" { s.path[n] = b'/'; n += 1; }
        s.path[n..n + NAME.len()].copy_from_slice(NAME);
        s.path_len = n + NAME.len();

        let mut buf = [0u8; 512];
        if let Ok(fd) = open(s.path_str(), O_RDONLY, 0) {
            let len = read(fd, &mut buf).unwrap_or(0);
            let _ = close(fd);
            let mut at = 0;
            while s.count < SCORES_KEPT {
                let (Some(score), Some(lines), Some(level)) =
                    (parse_number(&buf[..len], &mut at), parse_number(&buf[..len], &mut at),
                     parse_number(&buf[..len], &mut at)) else { break };
                s.list[s.count] = Score { score, lines, level };
                s.count += 1;
            }
        }
        s
    }

    fn path_str(&self) -> &str {
        core::str::from_utf8(&self.path[..self.path_len]).unwrap_or("/.cykis_scores")
    }

    fn save(&self) {
        let mut buf = [0u8; SCORES_KEPT * 36];
        let mut n = 0;
        for s in &self.list[..self.count] {
            for (i, v) in [s.score, s.lines, s.level].iter().enumerate() {
                n += format_number(*v, &mut buf[n..]);
                buf[n] = if i == 2 { b'\n' } else { b' ' };
                n += 1;
            }
        }
        if let Ok(fd) = open(self.path_str(), O_WRONLY | O_CREAT | O_TRUNC, 0o644) {
            let _ = write(fd, &buf[..n]);
            let _ = close(fd);
        }
    }

    /// Adds a finished game; returns its place, if it made the list.
    fn record(&mut self, entry: Score) -> Option<usize> {
        if entry.score == 0 { return None; }
        let mut at = 0;
        while at < self.count && self.list[at].score >= entry.score { at += 1; }
        if at >= SCORES_KEPT { return None; }
        if self.count < SCORES_KEPT { self.count += 1; }
        let mut i = self.count - 1;
        while i > at { self.list[i] = self.list[i - 1]; i -= 1; }
        self.list[at] = entry;
        self.save();
        Some(at)
    }

    fn best(&self) -> u32 { if self.count > 0 { self.list[0].score } else { 0 } }
}

// ---- The game -------------------------------------------------------------

struct GameState {
    board: [[u8; BOARD_W]; ROWS],
    bag: PieceBag,
    cur_piece: usize,
    queue: [usize; QUEUE],
    hold: Option<usize>,
    hold_used: bool,
    cur_rot: usize,
    cur_x: i32,
    cur_y: i32,
    lowest_y: i32,
    score: u32,
    lines: u32,
    level: u32,
    clear_rows: [usize; 4],
    clear_count: usize,
    board_revision: u32,
    game_over: bool,
}

impl GameState {
    fn new() -> Self {
        let mut bag = PieceBag::new();
        let mut queue = [0; QUEUE];
        let first = bag.next();
        for q in queue.iter_mut() { *q = bag.next(); }
        let mut game = Self {
            board: [[0; BOARD_W]; ROWS], bag, cur_piece: first, queue, hold: None, hold_used: false,
            cur_rot: 0, cur_x: 3, cur_y: 0, lowest_y: 0, score: 0, lines: 0, level: 1,
            clear_rows: [0; 4], clear_count: 0, board_revision: 0, game_over: false,
        };
        game.spawn(first);
        game
    }

    fn fits(&self, piece: usize, rot: usize, px: i32, py: i32) -> bool {
        for row in 0..4 {
            for col in 0..4 {
                if !piece_has_cell(piece, rot, row, col) { continue; }
                let bx = px + col as i32;
                let by = py + row as i32;
                if bx < 0 || bx >= BOARD_W as i32 || by < 0 || by >= ROWS as i32 { return false; }
                if self.board[by as usize][bx as usize] != 0 { return false; }
            }
        }
        true
    }

    fn grounded(&self) -> bool { !self.fits(self.cur_piece, self.cur_rot, self.cur_x, self.cur_y + 1) }

    fn spawn(&mut self, piece: usize) {
        self.cur_piece = piece;
        self.cur_rot = 0;
        self.cur_x = 3;
        self.cur_y = 0;
        if !self.fits(piece, 0, 3, 0) { self.game_over = true; return; }
        if self.fits(piece, 0, 3, 1) { self.cur_y = 1; } // drop into view at once
        self.lowest_y = self.cur_y;
    }

    fn spawn_next(&mut self) {
        let next = self.queue[0];
        for i in 0..QUEUE - 1 { self.queue[i] = self.queue[i + 1]; }
        self.queue[QUEUE - 1] = self.bag.next();
        self.hold_used = false;
        self.spawn(next);
    }

    fn try_move(&mut self, dx: i32, dy: i32) -> bool {
        if !self.fits(self.cur_piece, self.cur_rot, self.cur_x + dx, self.cur_y + dy) { return false; }
        self.cur_x += dx;
        self.cur_y += dy;
        true
    }

    fn try_rotate(&mut self, ccw: bool) -> bool {
        if self.cur_piece == PIECE_O { return false; }
        let to = (self.cur_rot + if ccw { 3 } else { 1 }) & 3;
        let table = if self.cur_piece == PIECE_I { &KICKS_I } else { &KICKS };
        for &(kx, ky) in table[self.cur_rot][ccw as usize].iter() {
            let (x, y) = (self.cur_x + kx as i32, self.cur_y + ky as i32);
            if self.fits(self.cur_piece, to, x, y) {
                self.cur_x = x;
                self.cur_y = y;
                self.cur_rot = to;
                return true;
            }
        }
        false
    }

    fn try_hold(&mut self) -> bool {
        if self.hold_used { return false; }
        let current = self.cur_piece;
        match self.hold {
            None => { self.hold = Some(current); self.spawn_next(); }
            Some(held) => { self.hold = Some(current); self.spawn(held); }
        }
        self.hold_used = true;
        self.board_revision = self.board_revision.wrapping_add(1);
        true
    }

    /// Fixes the piece; full rows start flashing. Returns the rows filled.
    fn lock_piece(&mut self) -> usize {
        self.board_revision = self.board_revision.wrapping_add(1);
        let mut visible = false;
        for row in 0..4 {
            for col in 0..4 {
                if !piece_has_cell(self.cur_piece, self.cur_rot, row, col) { continue; }
                let (bx, by) = ((self.cur_x + col as i32) as usize, (self.cur_y + row as i32) as usize);
                self.board[by][bx] = PIECE_COLORS[self.cur_piece];
                if by >= HIDDEN { visible = true; }
            }
        }
        if !visible { self.game_over = true; return 0; }
        self.clear_count = 0;
        for row in 0..ROWS {
            if self.board[row].iter().all(|&c| c != 0) {
                self.clear_rows[self.clear_count] = row;
                self.clear_count += 1;
            }
        }
        if self.clear_count == 0 { self.spawn_next(); }
        else {
            self.score = self.score.saturating_add(LINE_POINTS[self.clear_count] * self.level);
            self.lines += self.clear_count as u32;
            self.level = 1 + self.lines / LINES_PER_LEVEL;
        }
        self.clear_count
    }

    /// Removes the flashed rows and brings the next piece.
    fn finish_clear(&mut self) {
        for i in 0..self.clear_count {
            let row = self.clear_rows[i]; // top first, so later rows stay put
            for r in (1..=row).rev() { self.board[r] = self.board[r - 1]; }
            self.board[0] = [0; BOARD_W];
        }
        self.clear_count = 0;
        self.board_revision = self.board_revision.wrapping_add(1);
        self.spawn_next();
    }

    fn gravity_period_ms(&self) -> u32 {
        GRAVITY[(self.level.max(1).min(GRAVITY.len() as u32) - 1) as usize]
    }

    fn ghost_y(&self) -> i32 {
        let mut y = self.cur_y;
        while self.fits(self.cur_piece, self.cur_rot, self.cur_x, y + 1) { y += 1; }
        y
    }
}

// ---- Drawing --------------------------------------------------------------

fn draw_block(x: i16, y: i16, color: u8, width: i16, height: i16) {
    if width <= 0 || height <= 0 || width > 26 || height > 21 { return; }
    let mut sprite = [255u8; 26 * 21];
    let w = width as usize;
    let h = height as usize;
    for py in 1..h.saturating_sub(1) {
        for px in 1..w.saturating_sub(1) {
            sprite[py * w + px] = color;
        }
    }
    // Bevelled, indexed-colour tile. 255 is the graphics API's transparent index.
    for py in 2..h.saturating_sub(3) {
        for px in 2..w.saturating_sub(3) {
            if py < 4 || px < 4 { sprite[py * w + px] = 15; }
        }
    }
    for py in 3..h.saturating_sub(3) {
        for px in w.saturating_sub(4)..w.saturating_sub(2) {
            sprite[py * w + px] = 8;
        }
    }
    let _ = gfx_draw_bitmap(x, y, w as u32, h as u32, w as u32, GFX_BITMAP_INDEX8, &sprite[..w * h]);
}

fn cell_pos(col: i32, row: i32) -> Option<(i16, i16)> {
    let vis = row - HIDDEN as i32;
    if col < 0 || col >= BOARD_W as i32 || vis < 0 || vis >= BOARD_H as i32 { return None; }
    Some((BOARD_X + col as i16 * CELL_W, BOARD_Y + vis as i16 * CELL_H))
}

fn draw_piece(piece: usize, rot: usize, px: i32, py: i32, color: u8, ghost: bool) {
    for row in 0..4 {
        for col in 0..4 {
            if !piece_has_cell(piece, rot, row, col) { continue; }
            let Some((x, y)) = cell_pos(px + col as i32, py + row as i32) else { continue };
            if ghost {
                gfx_fill_rect(x + 3, y + 3, CELL_W - 6, 2, color);
                gfx_fill_rect(x + 3, y + CELL_H - 5, CELL_W - 6, 2, color);
                gfx_fill_rect(x + 3, y + 3, 2, CELL_H - 6, color);
                gfx_fill_rect(x + CELL_W - 5, y + 3, 2, CELL_H - 6, color);
            } else {
                draw_block(x, y, color, CELL_W, CELL_H);
            }
        }
    }
}

fn font_rows(ch: u8) -> [u8; 5] {
    match ch {
        b'A' => [2, 5, 7, 5, 5], b'B' => [6, 5, 6, 5, 6], b'C' => [3, 4, 4, 4, 3],
        b'D' => [6, 5, 5, 5, 6], b'E' => [7, 4, 6, 4, 7], b'F' => [7, 4, 6, 4, 4],
        b'G' => [3, 4, 5, 5, 3], b'H' => [5, 5, 7, 5, 5], b'I' => [7, 2, 2, 2, 7],
        b'J' => [1, 1, 1, 5, 2], b'K' => [5, 5, 6, 5, 5], b'L' => [4, 4, 4, 4, 7],
        b'M' => [5, 7, 7, 5, 5], b'N' => [5, 7, 7, 7, 5], b'O' => [2, 5, 5, 5, 2],
        b'P' => [6, 5, 6, 4, 4], b'Q' => [2, 5, 5, 7, 3], b'R' => [6, 5, 6, 5, 5],
        b'S' => [3, 4, 2, 1, 6], b'T' => [7, 2, 2, 2, 2], b'U' => [5, 5, 5, 5, 7],
        b'V' => [5, 5, 5, 5, 2], b'W' => [5, 5, 7, 7, 5], b'X' => [5, 5, 2, 5, 5],
        b'Y' => [5, 5, 2, 2, 2], b'Z' => [7, 1, 2, 4, 7],
        b'0' => [7, 5, 5, 5, 7], b'1' => [2, 6, 2, 2, 7], b'2' => [6, 1, 2, 4, 7],
        b'3' => [6, 1, 2, 1, 6], b'4' => [5, 5, 7, 1, 1], b'5' => [7, 4, 6, 1, 6],
        b'6' => [3, 4, 6, 5, 2], b'7' => [7, 1, 2, 2, 2], b'8' => [2, 5, 2, 5, 2],
        b'9' => [2, 5, 3, 1, 6], b'/' => [1, 1, 2, 4, 4], b':' => [0, 2, 0, 2, 0],
        b'.' => [0, 0, 0, 0, 2], b'>' => [4, 2, 1, 2, 4],
        _ => [0; 5],
    }
}

fn draw_text(text: &[u8], x: i16, y: i16, color: u8, scale: i16) {
    const MAX_WIDTH: usize = 288;
    const MAX_HEIGHT: usize = 20;
    if scale <= 0 { return; }
    let scale = scale as usize;
    let width = text.len() * 4 * scale;
    let height = 5 * scale;
    if width == 0 || width > MAX_WIDTH || height > MAX_HEIGHT { return; }

    let mut bitmap = [255u8; MAX_WIDTH * MAX_HEIGHT];
    let pixel = color & 0x0F;
    for (character, &ch) in text.iter().enumerate() {
        let rows = font_rows(ch.to_ascii_uppercase());
        for row in 0..5 {
            for col in 0..3 {
                if rows[row] & (1 << (2 - col)) == 0 { continue; }
                for dy in 0..scale {
                    for dx in 0..scale {
                        bitmap[(row * scale + dy) * width + character * 4 * scale + col * scale + dx] = pixel;
                    }
                }
            }
        }
    }
    let _ = gfx_draw_bitmap(x, y, width as u32, height as u32, width as u32,
                            GFX_BITMAP_INDEX8, &bitmap[..width * height]);
}

fn draw_number(value: u32, x: i16, y: i16, color: u8, scale: i16) {
    let mut digits = [0u8; 10];
    let n = format_number(value, &mut digits);
    draw_text(&digits[..n], x, y, color, scale);
}

/// A piece by itself in a box, `size` pixels a cell, centred.
fn draw_preview(piece: usize, x: i16, y: i16, w: i16, h: i16, size: i16, dim: bool) {
    gfx_fill_rect(x, y, w, h, GRID_COLOR);
    gfx_fill_rect(x + 2, y + 2, w - 4, h - 4, 0);
    let (mut minc, mut maxc, mut minr, mut maxr) = (4, 0, 4, 0);
    for row in 0..4 {
        for col in 0..4 {
            if piece_has_cell(piece, 0, row, col) {
                minc = minc.min(col); maxc = maxc.max(col);
                minr = minr.min(row); maxr = maxr.max(row);
            }
        }
    }
    let pw = (maxc - minc + 1) as i16 * size;
    let ph = (maxr - minr + 1) as i16 * size;
    let color = if dim { GRID_COLOR } else { PIECE_COLORS[piece] };
    for row in minr..=maxr {
        for col in minc..=maxc {
            if piece_has_cell(piece, 0, row, col) {
                draw_block(x + (w - pw) / 2 + (col - minc) as i16 * size,
                           y + (h - ph) / 2 + (row - minr) as i16 * size, color, size, size);
            }
        }
    }
}

impl GameState {
    fn draw_board(&self, flash: bool) {
        gfx_fill_rect(BOARD_X - 4, BOARD_Y - 4, BOARD_W as i16 * CELL_W + 8, BOARD_H as i16 * CELL_H + 8, GRID_COLOR);
        gfx_fill_rect(BOARD_X, BOARD_Y, BOARD_W as i16 * CELL_W, BOARD_H as i16 * CELL_H, BOARD_COLOR);
        for row in HIDDEN..ROWS {
            let flashing = flash && self.clear_rows[..self.clear_count].contains(&row);
            for col in 0..BOARD_W {
                let Some((x, y)) = cell_pos(col as i32, row as i32) else { continue };
                let color = self.board[row][col];
                if flashing { gfx_fill_rect(x, y, CELL_W, CELL_H, 15); }
                else if color != 0 { draw_block(x, y, color, CELL_W, CELL_H); }
            }
        }
    }

    fn restore_cell(&self, col: i32, row: i32) {
        let Some((x, y)) = cell_pos(col, row) else { return };
        gfx_fill_rect(x, y, CELL_W, CELL_H, BOARD_COLOR);
        let color = self.board[row as usize][col as usize];
        if color != 0 { draw_block(x, y, color, CELL_W, CELL_H); }
    }

    fn erase_piece_at(&self, piece: usize, rot: usize, px: i32, py: i32) {
        for row in 0..4 {
            for col in 0..4 {
                if piece_has_cell(piece, rot, row, col) { self.restore_cell(px + col as i32, py + row as i32); }
            }
        }
    }

    fn draw_falling(&self) {
        if self.clear_count > 0 || self.game_over { return; }
        let ghost_y = self.ghost_y();
        if ghost_y != self.cur_y {
            draw_piece(self.cur_piece, self.cur_rot, self.cur_x, ghost_y, GRID_COLOR, true);
        }
        draw_piece(self.cur_piece, self.cur_rot, self.cur_x, self.cur_y, PIECE_COLORS[self.cur_piece], false);
    }

    fn draw_stats(&self, best: u32) {
        // Only the numbers: the labels are drawn once, by draw_frame_text.
        let x = PANEL_X;
        for &(value, nx, ny, color) in [(self.score, x, 68, 15), (self.lines, x, 110, 14),
                                         (self.level, x + 150, 110, 11), (best.max(self.score), x, 152, 10)].iter() {
            gfx_fill_rect(nx, ny, 140, 20, 0);
            draw_number(value, nx, ny, color, 4);
        }
    }

    fn draw_side(&self) {
        let x = PANEL_X;
        gfx_fill_rect(x, 190, 300, 170, 0);
        draw_text(b"NEXT", x, 194, 7, 2);
        draw_preview(self.queue[0], x, 208, 96, 80, 20, false);
        for i in 1..QUEUE {
            draw_preview(self.queue[i], x + 100, 208 + (i as i16 - 1) * 42, 64, 38, 12, false);
        }
        draw_text(b"HOLD", x + 184, 194, 7, 2);
        if let Some(piece) = self.hold {
            draw_preview(piece, x + 184, 208, 96, 80, 20, self.hold_used);
        } else {
            gfx_fill_rect(x + 184, 208, 96, 80, GRID_COLOR);
            gfx_fill_rect(x + 186, 210, 92, 76, 0);
        }
    }
}

fn draw_frame_text() {
    gfx_fill_rect(PANEL_X, 20, 300, 30, 0);
    draw_text(b"CYKIS", PANEL_X, 20, 12, 4);
    let x = PANEL_X;
    draw_text(b"SCORE", x, 56, 7, 2);
    draw_text(b"LINES", x, 98, 7, 2);
    draw_text(b"LEVEL", x + 150, 98, 7, 2);
    draw_text(b"BEST", x, 140, 7, 2);
    draw_text(b"AD MOVE   W Z TURN", x, 380, 7, 2);
    draw_text(b"S DOWN    SPACE DROP", x, 394, 7, 2);
    draw_text(b"C HOLD    P PAUSE", x, 408, 7, 2);
    draw_text(b"M SOUND   Q QUIT", x, 422, 7, 2);
}

fn draw_box(lines: &[&[u8]], highlight: Option<usize>) {
    let h = 30 + lines.len() as i16 * 18;
    let (x, y, w) = (60i16, 150i16, 220i16);
    gfx_fill_rect(x, y, w, h, 4);
    gfx_fill_rect(x + 4, y + 4, w - 8, h - 8, 0);
    for (i, line) in lines.iter().enumerate() {
        let scale = if i == 0 { 3 } else { 2 };
        let tw = line.len() as i16 * 4 * scale;
        let color = if Some(i) == highlight { 14 } else { 15 };
        draw_text(line, x + (w - tw) / 2, y + 14 + i as i16 * 18, color, scale);
    }
}

fn draw_game_over(scores: &Scores, rank: Option<usize>) {
    let mut text = [[b' '; 20]; 8];
    let mut lines: [&[u8]; 10] = [b""; 10];
    let mut n = 0;
    lines[n] = b"GAME OVER"; n += 1;
    let shown = scores.count.min(5);
    for i in 0..shown {
        let row = &mut text[i];
        let mut k = 0;
        row[k] = if rank == Some(i) { b'>' } else { b' ' }; k += 1;
        k += format_number(i as u32 + 1, &mut row[k..]);
        row[k] = b'.'; k += 2;
        k += format_number(scores.list[i].score, &mut row[k..]);
        k += 1;
        row[k] = b'L'; k += 1;
        k += format_number(scores.list[i].level, &mut row[k..]);
        let _ = k;
    }
    for i in 0..shown {
        let len = text[i].iter().rposition(|&c| c != b' ').map(|p| p + 1).unwrap_or(0);
        lines[n] = unsafe { core::slice::from_raw_parts(text[i].as_ptr(), len) };
        n += 1;
    }
    lines[n] = b""; n += 1;
    lines[n] = b"ENTER PLAY  Q QUIT"; n += 1;
    draw_box(&lines[..n], rank.map(|r| r + 1));
}

// ---- Main loop --------------------------------------------------------------

/// Plays one game; returns false when the player quits.
fn play(scores: &mut Scores, sound: &mut Sound) -> bool {
    gfx_clear(0);
    let mut game = GameState::new();
    let mut gravity_elapsed = 0u32;
    let mut lock_elapsed = 0u32;
    let mut lock_resets = 0u8;
    let mut clear_elapsed = 0u32;
    let mut paused = false;
    draw_frame_text();
    game.draw_board(false);
    game.draw_falling();
    game.draw_stats(scores.best());
    game.draw_side();
    let mut shown = (game.score, game.lines, game.level, game.queue, game.hold, game.hold_used, game.board_revision);

    while !game.game_over {
        let previous = (game.cur_piece, game.cur_rot, game.cur_x, game.cur_y, game.ghost_y());
        msleep(FRAME_MS);
        sound.update(FRAME_MS);
        let mut changed = false;
        let mut redraw_board = false;

        // Every key that arrived this frame, so held keys repeat at the keyboard's rate.
        while let Some(key) = try_read_char() {
            match key {
                0x03 | b'q' | b'Q' => { sound.stop(); return false; }
                b'p' | b'P' => {
                    paused = !paused;
                    sound.stop();
                    if paused { draw_box(&[b"PAUSED", b"", b"P TO PLAY ON"], None); }
                    else { redraw_board = true; }
                    changed = true;
                }
                b'm' | b'M' => { sound.on = !sound.on; if !sound.on { sound.stop(); } }
                _ if paused || game.clear_count > 0 => {}
                0x82 | b'a' | b'A' => { if game.try_move(-1, 0) { changed = true; } }
                0x83 | b'd' | b'D' => { if game.try_move(1, 0) { changed = true; } }
                0x80 | b'w' | b'W' => {
                    if game.try_rotate(false) { changed = true; sound.play(&[(880, 20)]); }
                }
                b'z' | b'Z' => { if game.try_rotate(true) { changed = true; sound.play(&[(880, 20)]); } }
                0x81 | b's' | b'S' => {
                    if game.try_move(0, 1) {
                        game.score = game.score.saturating_add(1);
                        gravity_elapsed = 0;
                        changed = true;
                    }
                }
                b'c' | b'C' => {
                    if game.try_hold() {
                        lock_elapsed = 0; lock_resets = 0; gravity_elapsed = 0;
                        changed = true; redraw_board = true;
                        sound.play(&[(660, 20), (880, 20)]);
                    }
                }
                b' ' => {
                    let start = game.cur_y;
                    while game.try_move(0, 1) {}
                    game.score = game.score.saturating_add(((game.cur_y - start) as u32) * 2);
                    let rows = game.lock_piece();
                    sound_for_lock(sound, rows, &game, true);
                    lock_elapsed = 0; lock_resets = 0; gravity_elapsed = 0;
                    changed = true; redraw_board = true;
                }
                _ => {}
            }
            if game.game_over { break; }
        }
        if paused { continue; }

        if game.clear_count > 0 {
            clear_elapsed += FRAME_MS;
            if clear_elapsed >= CLEAR_FLASH_MS {
                clear_elapsed = 0;
                game.finish_clear();
                gravity_elapsed = 0;
            }
            redraw_board = true;
            changed = true;
        } else if !game.game_over {
            // A move or turn on the ground gives more time, up to a limit.
            if changed && game.grounded() && lock_resets < MAX_LOCK_RESETS {
                lock_elapsed = 0;
                lock_resets += 1;
            }
            gravity_elapsed += FRAME_MS;
            while gravity_elapsed >= game.gravity_period_ms() {
                gravity_elapsed -= game.gravity_period_ms();
                if !game.try_move(0, 1) { gravity_elapsed = 0; break; }
                changed = true;
                if game.cur_y > game.lowest_y { game.lowest_y = game.cur_y; lock_resets = 0; lock_elapsed = 0; }
            }
            if game.grounded() {
                lock_elapsed += FRAME_MS;
                if lock_elapsed >= LOCK_DELAY_MS {
                    let rows = game.lock_piece();
                    sound_for_lock(sound, rows, &game, false);
                    lock_elapsed = 0; lock_resets = 0; gravity_elapsed = 0;
                    changed = true; redraw_board = true;
                }
            } else {
                lock_elapsed = 0;
            }
        }

        if changed && !game.game_over {
            if redraw_board || game.board_revision != shown.6 {
                game.draw_board(game.clear_count > 0 && (clear_elapsed / 50) % 2 == 0);
            } else {
                let (piece, rot, x, y, ghost) = previous;
                game.erase_piece_at(piece, rot, x, y);
                if ghost != y { game.erase_piece_at(piece, rot, x, ghost); }
            }
            game.draw_falling();
            let now = (game.score, game.lines, game.level, game.queue, game.hold, game.hold_used, game.board_revision);
            if (now.0, now.1, now.2) != (shown.0, shown.1, shown.2) { game.draw_stats(scores.best()); }
            if now.3 != shown.3 || now.4 != shown.4 || now.5 != shown.5 { game.draw_side(); }
            shown = now;
        }
    }

    sound.play(&[(392, 150), (330, 150), (262, 150), (196, 300)]);
    game.draw_stats(scores.best());
    let rank = scores.record(Score { score: game.score, lines: game.lines, level: game.level });
    draw_game_over(scores, rank);
    // Play the notes out and drain the keys that ended the game, then wait
    // for a choice with the blocking call the shell uses (the polling call
    // can miss keys here).
    for _ in 0..40 {
        msleep(FRAME_MS);
        sound.update(FRAME_MS);
    }
    sound.stop();
    while try_read_char().is_some() {}
    loop {
        match read_char() {
            b'\n' | b'\r' => return true,
            0x03 | b'q' | b'Q' => { sound.stop(); return false; }
            _ => {}
        }
    }
}

fn sound_for_lock(sound: &mut Sound, rows: usize, game: &GameState, hard: bool) {
    if game.game_over { return; }
    match rows {
        0 => sound.play(if hard { &[(147, 30)] } else { &[(196, 25)] }),
        4 => sound.play(&[(523, 60), (659, 60), (784, 60), (1047, 60), (1319, 120)]),
        _ if game.lines % LINES_PER_LEVEL < rows as u32 => {
            sound.play(&[(784, 70), (988, 70), (1175, 70), (1568, 140)])
        }
        _ => sound.play(&[(523, 40), (659, 40), (784, 60)]),
    }
}

#[no_mangle]
#[link_section = ".entry"]
pub extern "C" fn main(_argc: isize, _argv: *const *const u8, envp: *const *const u8) -> i32 {
    if gfx_set_mode(GFX_MODE_640X480) != 0 {
        gfx_set_mode(GFX_MODE_TEXT);
        println("CYKIS: VGA 640x480 mode unavailable.");
        return -1;
    }
    let mut scores = Scores::load(envp);
    let mut sound = Sound { notes: [(0, 0); 6], count: 0, index: 0, left_ms: 0, on: true };
    while play(&mut scores, &mut sound) {}
    sound.stop();
    gfx_set_mode(GFX_MODE_TEXT);
    0
}

#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    sound_speaker(0);
    exit(101)
}
