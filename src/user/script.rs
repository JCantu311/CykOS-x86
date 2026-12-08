//! The CykShell command language: a POSIX-style shell interpreter.
//!
//! This module is shared by CykShell (src/user/shell.rs, which runs it inside
//! the kernel with in-memory pipes) and by the user-space /bin/sh
//! (src/user/sh.rs, which runs it with fork, exec and pipes from libc). Each
//! supplies a `Host` for what differs between them: running programs,
//! pipelines, command substitution, redirections and the file system.
//!
//! Supported: quoting ('...', "...", \), parameter expansion ($x, ${x},
//! ${x:-w} ${x:=w} ${x:?w} ${x:+w} and the forms without ':', ${#x}, ${x%p}
//! ${x%%p} ${x#p} ${x##p}, ${x:off:len}, ${x/p/r} ${x//p/r}), the special
//! parameters $? $$ $! $# $@ $* $- $0-$9 ${10}..., command substitution $(...)
//! and `...`, arithmetic $((...)), ~, field splitting on IFS, globbing (* ? [])
//! pipelines, ! , && || ; & and newlines, if/elif/else, while, until, for,
//! case, { } and ( ) groups, functions (name() and `function name`), local,
//! redirections (< > >> >| <> <& >& n> n>&m n<&- here-documents << and <<-),
//! and the builtins : . break cd command continue echo eval exec exit export
//! false getopts local printf pwd read readonly return set shift source test [
//! trap true type unset wait.
#![allow(dead_code)]

use alloc::boxed::Box;
use alloc::rc::Rc;
use alloc::vec::Vec;
use core::cell::RefCell;

pub type Bytes = Vec<u8>;

// ===========================================================================
// Syntax tree
// ===========================================================================

pub enum Cmd {
    Simple(Simple),
    Pipeline(bool, Vec<Cmd>),
    And(Box<Cmd>, Box<Cmd>),
    Or(Box<Cmd>, Box<Cmd>),
    Seq(Vec<Cmd>),
    Bg(Box<Cmd>),
    If(Vec<(Cmd, Cmd)>, Option<Box<Cmd>>),
    Loop(bool, Box<Cmd>, Box<Cmd>),
    For(Bytes, Option<Vec<Bytes>>, Box<Cmd>),
    Case(Bytes, Vec<(Vec<Bytes>, Cmd)>),
    Group(Box<Cmd>),
    Sub(Box<Cmd>),
    Func(Bytes, Rc<Cmd>),
    Redir(Box<Cmd>, Vec<Redir>),
}

pub struct Simple {
    assigns: Vec<Bytes>,
    words: Vec<Bytes>,
    redirs: Vec<Redir>,
}

pub struct Redir {
    fd: i32,
    op: u8,
    target: Bytes,
    here: Option<Rc<RefCell<Here>>>,
}

pub struct Here {
    delim: Bytes,
    strip: bool,
    quoted: bool,
    body: Bytes,
}

/// A redirection ready to apply, for the host.
pub struct Io {
    pub fd: i32,
    pub kind: IoKind,
}

pub enum IoKind {
    Read(Bytes),
    Write(Bytes),
    Append(Bytes),
    ReadWrite(Bytes),
    Dup(i32),
    Close,
    Here(Bytes),
}

// Operator tokens.
const OP_SEMI: u8 = b';';
const OP_DSEMI: u8 = b'S';
const OP_AMP: u8 = b'&';
const OP_AND: u8 = b'A';
const OP_PIPE: u8 = b'|';
const OP_OR: u8 = b'O';
const OP_LPAREN: u8 = b'(';
const OP_RPAREN: u8 = b')';
const R_IN: u8 = b'<';
const R_OUT: u8 = b'>';
const R_APPEND: u8 = b'a';
const R_HERE: u8 = b'h';
const R_HERESTRIP: u8 = b'H';
const R_DUPIN: u8 = b'D';
const R_DUPOUT: u8 = b'd';
const R_RW: u8 = b'x';
const R_CLOBBER: u8 = b'c';

fn is_redir_op(op: u8) -> bool {
    matches!(op, R_IN | R_OUT | R_APPEND | R_HERE | R_HERESTRIP | R_DUPIN | R_DUPOUT | R_RW | R_CLOBBER)
}

#[derive(Clone, PartialEq)]
enum Tok {
    Word(Bytes),
    Op(u8),
    IoNum(i32),
    Nl,
    Eof,
}

pub enum PErr {
    Incomplete,
    Syntax(Bytes),
}

const KEYWORDS: &[&[u8]] = &[
    b"if", b"then", b"elif", b"else", b"fi", b"do", b"done", b"case", b"esac", b"while", b"until",
    b"for", b"in", b"{", b"}", b"!", b"function",
];

fn is_name_start(c: u8) -> bool { c == b'_' || c.is_ascii_alphabetic() }
fn is_name_char(c: u8) -> bool { c == b'_' || c.is_ascii_alphanumeric() }

fn is_name(w: &[u8]) -> bool {
    !w.is_empty() && is_name_start(w[0]) && w.iter().all(|&c| is_name_char(c))
}

fn assign_split(w: &[u8]) -> Option<usize> {
    if w.is_empty() || !is_name_start(w[0]) { return None; }
    let mut i = 1;
    while i < w.len() && is_name_char(w[i]) { i += 1; }
    if i < w.len() && w[i] == b'=' { Some(i) } else { None }
}

fn cat(parts: &[&[u8]]) -> Bytes {
    let mut v = Vec::new();
    for p in parts { v.extend_from_slice(p); }
    v
}

pub fn itoa(n: i64) -> Bytes {
    let mut buf = [0u8; 24];
    let mut i = buf.len();
    let neg = n < 0;
    let mut u = n.unsigned_abs();
    loop {
        i -= 1;
        let (quotient, remainder) = div_rem_u64(u, 10);
        buf[i] = b'0' + remainder as u8;
        u = quotient;
        if u == 0 { break; }
    }
    if neg { i -= 1; buf[i] = b'-'; }
    buf[i..].to_vec()
}

// Keep i64 shell arithmetic independent of compiler-provided 64-bit division.
fn div_rem_u64(value: u64, divisor: u64) -> (u64, u64) {
    let mut quotient = 0u64;
    let mut remainder = 0u64;
    for bit in (0..64).rev() {
        remainder = (remainder << 1) | ((value >> bit) & 1);
        if remainder >= divisor {
            remainder -= divisor;
            quotient |= 1u64 << bit;
        }
    }
    (quotient, remainder)
}

fn wrapping_div_rem_i64(dividend: i64, divisor: i64) -> (i64, i64) {
    let (quotient, remainder) = div_rem_u64(dividend.unsigned_abs(), divisor.unsigned_abs());
    let quotient = if (dividend < 0) != (divisor < 0) {
        (quotient as i64).wrapping_neg()
    } else {
        quotient as i64
    };
    let remainder = if dividend < 0 {
        (remainder as i64).wrapping_neg()
    } else {
        remainder as i64
    };
    (quotient, remainder)
}

#[cfg(test)]
mod division_tests {
    use super::{div_rem_u64, format_int, itoa, wrapping_div_rem_i64};

    #[test]
    fn unsigned_division_matches_rust_for_edge_values() {
        let values = [0, 1, 9, 10, u32::MAX as u64, 1u64 << 32, 1u64 << 63, u64::MAX];
        let divisors = [1, 2, 3, 7, 10, 16, 1u64 << 32, 1u64 << 63, u64::MAX];
        for value in values {
            for divisor in divisors {
                let (quotient, remainder) = div_rem_u64(value, divisor);
                assert_eq!(quotient, value / divisor);
                assert_eq!(remainder, value % divisor);
            }
        }
    }

    #[test]
    fn signed_wrapping_division_matches_rust_for_edge_values() {
        let values = [i64::MIN, i64::MIN + 1, -101, -1, 0, 1, 101, i64::MAX];
        let divisors = [i64::MIN, -17, -1, 1, 17, i64::MAX];
        for dividend in values {
            for divisor in divisors {
                let (quotient, remainder) = wrapping_div_rem_i64(dividend, divisor);
                assert_eq!(quotient, dividend.wrapping_div(divisor));
                assert_eq!(remainder, dividend.wrapping_rem(divisor));
            }
        }
    }

    #[test]
    fn integer_formatting_handles_signed_extremes() {
        assert_eq!(itoa(i64::MIN), b"-9223372036854775808");
        assert_eq!(itoa(i64::MAX), b"9223372036854775807");
        assert_eq!(format_int(i64::MIN, b'd', &[], None), b"-9223372036854775808");
        assert_eq!(format_int(-1, b'x', &[], None), b"ffffffffffffffff");
    }
}

/// Parses a decimal integer (with optional sign and surrounding blanks).
pub fn atoi(s: &[u8]) -> Option<i64> {
    let s = trim(s);
    let (neg, d) = match s.first() {
        Some(b'-') => (true, &s[1..]),
        Some(b'+') => (false, &s[1..]),
        _ => (false, s),
    };
    if d.is_empty() || !d.iter().all(|c| c.is_ascii_digit()) { return None; }
    let mut n: i64 = 0;
    for &c in d { n = n.wrapping_mul(10).wrapping_add((c - b'0') as i64); }
    Some(if neg { n.wrapping_neg() } else { n })
}

fn trim(mut s: &[u8]) -> &[u8] {
    while let Some((&c, r)) = s.split_first() { if c == b' ' || c == b'\t' || c == b'\n' || c == b'\r' { s = r } else { break } }
    while let Some((&c, r)) = s.split_last() { if c == b' ' || c == b'\t' || c == b'\n' || c == b'\r' { s = r } else { break } }
    s
}

// ===========================================================================
// Parser
// ===========================================================================

pub struct Parser<'a> {
    s: &'a [u8],
    pos: usize,
    peeked: Option<Tok>,
    here: Vec<Rc<RefCell<Here>>>,
    /// Compound commands open around the one being parsed.
    nest: u32,
}

/// Deepest nesting of compound commands ({ }, ( ), if, while...) the parser
/// accepts. The parser and executor recurse once per level, on the kernel
/// stack in CykShell's case, so the input must not choose the depth.
const MAX_PARSE_NEST: u32 = 64;
/// Deepest nesting of $(...): each level keeps a capture buffer.
const MAX_SUBST_NEST: u32 = 8;
/// Deepest nesting of operators and parentheses in $((...)).
const MAX_ARITH_NEST: u32 = 128;

impl<'a> Parser<'a> {
    pub fn new(s: &'a [u8]) -> Self {
        Parser { s, pos: 0, peeked: None, here: Vec::new(), nest: 0 }
    }

    fn at(&self, i: usize) -> u8 { if i < self.s.len() { self.s[i] } else { 0 } }

    // ---- lexer ----------------------------------------------------------

    fn lex(&mut self) -> Result<Tok, PErr> {
        loop {
            let c = self.at(self.pos);
            if c == b' ' || c == b'\t' || c == b'\r' {
                self.pos += 1;
            } else if c == b'\\' && self.at(self.pos + 1) == b'\n' {
                self.pos += 2;
            } else if c == b'#' {
                while self.pos < self.s.len() && self.s[self.pos] != b'\n' { self.pos += 1; }
            } else {
                break;
            }
        }
        if self.pos >= self.s.len() { return Ok(Tok::Eof); }
        let c = self.s[self.pos];
        let n = self.at(self.pos + 1);
        let n2 = self.at(self.pos + 2);
        let (op, len) = match c {
            b'\n' => {
                self.pos += 1;
                self.read_heredocs()?;
                return Ok(Tok::Nl);
            }
            b';' => if n == b';' { (OP_DSEMI, 2) } else { (OP_SEMI, 1) },
            b'&' => if n == b'&' { (OP_AND, 2) } else { (OP_AMP, 1) },
            b'|' => if n == b'|' { (OP_OR, 2) } else { (OP_PIPE, 1) },
            b'(' => (OP_LPAREN, 1),
            b')' => (OP_RPAREN, 1),
            b'<' => match n {
                b'<' => if n2 == b'-' { (R_HERESTRIP, 3) } else { (R_HERE, 2) },
                b'&' => (R_DUPIN, 2),
                b'>' => (R_RW, 2),
                _ => (R_IN, 1),
            },
            b'>' => match n {
                b'>' => (R_APPEND, 2),
                b'&' => (R_DUPOUT, 2),
                b'|' => (R_CLOBBER, 2),
                _ => (R_OUT, 1),
            },
            _ => (0, 0),
        };
        if len > 0 {
            self.pos += len;
            return Ok(Tok::Op(op));
        }
        // An IO number: digits directly followed by < or >.
        let mut j = self.pos;
        while j < self.s.len() && self.s[j].is_ascii_digit() { j += 1; }
        if j > self.pos && j - self.pos < 4 && (self.at(j) == b'<' || self.at(j) == b'>') {
            let n = atoi(&self.s[self.pos..j]).unwrap_or(0) as i32;
            self.pos = j;
            return Ok(Tok::IoNum(n));
        }
        self.word()
    }

    fn word(&mut self) -> Result<Tok, PErr> {
        let start = self.pos;
        let mut has_cont = false;
        while self.pos < self.s.len() {
            let c = self.s[self.pos];
            match c {
                b' ' | b'\t' | b'\r' | b'\n' | b';' | b'&' | b'|' | b'<' | b'>' | b'(' | b')' => break,
                b'\\' => {
                    if self.at(self.pos + 1) == b'\n' { has_cont = true; }
                    self.pos += 2;
                }
                b'\'' => { self.pos += 1; self.skip_sq()?; }
                b'"' => { self.pos += 1; self.skip_dq()?; }
                b'`' => { self.pos += 1; self.skip_bq()?; }
                b'$' => self.skip_dollar()?,
                _ => self.pos += 1,
            }
        }
        if self.pos > self.s.len() { self.pos = self.s.len(); }
        let raw = &self.s[start..self.pos];
        if !has_cont { return Ok(Tok::Word(raw.to_vec())); }
        // Remove backslash-newline line continuations outside single quotes.
        let mut w = Vec::with_capacity(raw.len());
        let (mut sq, mut dq) = (false, false);
        let mut i = 0;
        while i < raw.len() {
            let c = raw[i];
            if !sq && c == b'\\' && i + 1 < raw.len() {
                if raw[i + 1] == b'\n' { i += 2; continue; }
                w.push(c);
                w.push(raw[i + 1]);
                i += 2;
                continue;
            }
            if c == b'\'' && !dq { sq = !sq; }
            if c == b'"' && !sq { dq = !dq; }
            w.push(c);
            i += 1;
        }
        Ok(Tok::Word(w))
    }

    fn skip_sq(&mut self) -> Result<(), PErr> {
        while self.pos < self.s.len() {
            if self.s[self.pos] == b'\'' { self.pos += 1; return Ok(()); }
            self.pos += 1;
        }
        Err(PErr::Incomplete)
    }

    fn skip_dq(&mut self) -> Result<(), PErr> {
        while self.pos < self.s.len() {
            match self.s[self.pos] {
                b'"' => { self.pos += 1; return Ok(()); }
                b'\\' => self.pos += 2,
                b'`' => { self.pos += 1; self.skip_bq()?; }
                b'$' => self.skip_dollar()?,
                _ => self.pos += 1,
            }
        }
        Err(PErr::Incomplete)
    }

    fn skip_bq(&mut self) -> Result<(), PErr> {
        while self.pos < self.s.len() {
            match self.s[self.pos] {
                b'`' => { self.pos += 1; return Ok(()); }
                b'\\' => self.pos += 2,
                _ => self.pos += 1,
            }
        }
        Err(PErr::Incomplete)
    }

    /// Skips a $ construct starting at pos (which is at the '$').
    fn skip_dollar(&mut self) -> Result<(), PErr> {
        let n = self.at(self.pos + 1);
        if n == b'(' {
            let arith = self.at(self.pos + 2) == b'(';
            self.pos += if arith { 3 } else { 2 };
            let mut depth = if arith { 2 } else { 1 };
            // Inside $( ) words may contain unbalanced ')' only in case
            // patterns; track "case ... in" loosely by counting esac.
            let mut case_depth = 0;
            let mut word_start = true;
            while self.pos < self.s.len() {
                let c = self.s[self.pos];
                match c {
                    b'\\' => { self.pos += 2; word_start = false; continue; }
                    b'\'' => { self.pos += 1; self.skip_sq()?; word_start = false; continue; }
                    b'"' => { self.pos += 1; self.skip_dq()?; word_start = false; continue; }
                    b'`' => { self.pos += 1; self.skip_bq()?; word_start = false; continue; }
                    b'$' => { self.skip_dollar()?; word_start = false; continue; }
                    b'#' if word_start && !arith => {
                        while self.pos < self.s.len() && self.s[self.pos] != b'\n' { self.pos += 1; }
                        continue;
                    }
                    b'(' => depth += 1,
                    b')' => {
                        if case_depth > 0 && depth == 1 {
                            // a case pattern terminator
                        } else {
                            depth -= 1;
                            if depth == 0 { self.pos += 1; return Ok(()); }
                        }
                    }
                    _ => {}
                }
                if !arith && word_start && is_name_start(c) {
                    let mut j = self.pos;
                    while j < self.s.len() && is_name_char(self.s[j]) { j += 1; }
                    let w = &self.s[self.pos..j];
                    let end_ok = j >= self.s.len() || matches!(self.s[j], b' ' | b'\t' | b'\n' | b';' | b')');
                    if end_ok {
                        if w == b"case" { case_depth += 1; } else if w == b"esac" && case_depth > 0 { case_depth -= 1; }
                    }
                    self.pos = j;
                    word_start = false;
                    continue;
                }
                word_start = matches!(c, b' ' | b'\t' | b'\n' | b';' | b'&' | b'|' | b'(' | b')');
                self.pos += 1;
            }
            return Err(PErr::Incomplete);
        }
        if n == b'{' {
            self.pos += 2;
            while self.pos < self.s.len() {
                match self.s[self.pos] {
                    b'}' => { self.pos += 1; return Ok(()); }
                    b'\\' => self.pos += 2,
                    b'\'' => { self.pos += 1; self.skip_sq()?; }
                    b'"' => { self.pos += 1; self.skip_dq()?; }
                    b'`' => { self.pos += 1; self.skip_bq()?; }
                    b'$' => self.skip_dollar()?,
                    _ => self.pos += 1,
                }
            }
            return Err(PErr::Incomplete);
        }
        self.pos += 1;
        Ok(())
    }

    fn read_heredocs(&mut self) -> Result<(), PErr> {
        let pending = core::mem::take(&mut self.here);
        for h in pending {
            let mut hd = h.borrow_mut();
            let mut body = Vec::new();
            loop {
                if self.pos >= self.s.len() { return Err(PErr::Incomplete); }
                let start = self.pos;
                while self.pos < self.s.len() && self.s[self.pos] != b'\n' { self.pos += 1; }
                let mut line = &self.s[start..self.pos];
                let had_nl = self.pos < self.s.len();
                if had_nl { self.pos += 1; }
                if hd.strip { while let Some((&b'\t', r)) = line.split_first() { line = r; } }
                if line == &hd.delim[..] { break; }
                if !had_nl { return Err(PErr::Incomplete); }
                body.extend_from_slice(line);
                body.push(b'\n');
            }
            hd.body = body;
        }
        Ok(())
    }

    // ---- token stream ----------------------------------------------------

    fn peek(&mut self) -> Result<&Tok, PErr> {
        if self.peeked.is_none() {
            let t = self.lex()?;
            self.peeked = Some(t);
        }
        Ok(self.peeked.as_ref().unwrap())
    }

    fn next(&mut self) -> Result<Tok, PErr> {
        self.peek()?;
        Ok(self.peeked.take().unwrap())
    }

    fn is_kw(&mut self, kw: &[u8]) -> Result<bool, PErr> {
        Ok(matches!(self.peek()?, Tok::Word(w) if &w[..] == kw))
    }

    fn is_op(&mut self, op: u8) -> Result<bool, PErr> {
        Ok(matches!(self.peek()?, Tok::Op(o) if *o == op))
    }

    fn unexpected(&mut self) -> PErr {
        let t = match self.peek() { Ok(t) => t.clone(), Err(e) => return e };
        match t {
            Tok::Eof => PErr::Incomplete,
            Tok::Word(w) => PErr::Syntax(cat(&[b"unexpected '", &w, b"'"])),
            Tok::Nl => PErr::Syntax(b"unexpected newline".to_vec()),
            Tok::IoNum(_) => PErr::Syntax(b"unexpected redirection".to_vec()),
            Tok::Op(o) => {
                let s: &[u8] = match o {
                    OP_SEMI => b";", OP_DSEMI => b";;", OP_AMP => b"&", OP_AND => b"&&", OP_PIPE => b"|",
                    OP_OR => b"||", OP_LPAREN => b"(", OP_RPAREN => b")", _ => b"redirection",
                };
                PErr::Syntax(cat(&[b"unexpected '", s, b"'"]))
            }
        }
    }

    fn eat_kw(&mut self, kw: &[u8]) -> Result<(), PErr> {
        if self.is_kw(kw)? { self.next()?; Ok(()) } else {
            match self.unexpected() {
                PErr::Syntax(m) => Err(PErr::Syntax(cat(&[&m, b" (expected '", kw, b"')"]))),
                e => Err(e),
            }
        }
    }

    fn eat_op(&mut self, op: u8) -> Result<(), PErr> {
        if self.is_op(op)? { self.next()?; Ok(()) } else { Err(self.unexpected()) }
    }

    fn linebreak(&mut self) -> Result<(), PErr> {
        while *self.peek()? == Tok::Nl { self.next()?; }
        Ok(())
    }

    // ---- grammar ---------------------------------------------------------

    /// Parses the next complete command (up to a newline); None at the end.
    pub fn next_command(&mut self) -> Result<Option<Cmd>, PErr> {
        self.linebreak()?;
        if *self.peek()? == Tok::Eof { return Ok(None); }
        let mut items = Vec::new();
        loop {
            let c = self.and_or()?;
            match self.peek()?.clone() {
                Tok::Op(OP_SEMI) => { self.next()?; items.push(c); }
                Tok::Op(OP_AMP) => { self.next()?; items.push(Cmd::Bg(Box::new(c))); }
                Tok::Nl => { self.next()?; items.push(c); break; }
                Tok::Eof => { items.push(c); break; }
                _ => return Err(self.unexpected()),
            }
            match self.peek()? {
                Tok::Nl => { self.next()?; break; }
                Tok::Eof => break,
                _ => {}
            }
        }
        Ok(Some(if items.len() == 1 { items.pop().unwrap() } else { Cmd::Seq(items) }))
    }

    fn compound_list(&mut self, stops: &[&[u8]]) -> Result<Cmd, PErr> {
        self.linebreak()?;
        let mut items = Vec::new();
        loop {
            match self.peek()? {
                Tok::Eof | Tok::Op(OP_RPAREN) | Tok::Op(OP_DSEMI) => break,
                Tok::Word(w) if stops.iter().any(|s| &w[..] == *s) => break,
                _ => {}
            }
            let mut c = self.and_or()?;
            match self.peek()? {
                Tok::Op(OP_SEMI) => { self.next()?; }
                Tok::Op(OP_AMP) => { self.next()?; c = Cmd::Bg(Box::new(c)); }
                Tok::Nl => { self.next()?; }
                _ => { items.push(c); break; }
            }
            self.linebreak()?;
            items.push(c);
        }
        Ok(if items.len() == 1 { items.pop().unwrap() } else { Cmd::Seq(items) })
    }

    fn and_or(&mut self) -> Result<Cmd, PErr> {
        let mut left = self.pipeline()?;
        loop {
            if self.is_op(OP_AND)? {
                self.next()?;
                self.linebreak()?;
                let right = self.pipeline()?;
                left = Cmd::And(Box::new(left), Box::new(right));
            } else if self.is_op(OP_OR)? {
                self.next()?;
                self.linebreak()?;
                let right = self.pipeline()?;
                left = Cmd::Or(Box::new(left), Box::new(right));
            } else {
                return Ok(left);
            }
        }
    }

    fn pipeline(&mut self) -> Result<Cmd, PErr> {
        let bang = self.is_kw(b"!")?;
        if bang { self.next()?; }
        let mut cmds = Vec::new();
        cmds.push(self.command()?);
        while self.is_op(OP_PIPE)? {
            self.next()?;
            self.linebreak()?;
            cmds.push(self.command()?);
        }
        if cmds.len() == 1 && !bang { Ok(cmds.pop().unwrap()) } else { Ok(Cmd::Pipeline(bang, cmds)) }
    }

    fn command(&mut self) -> Result<Cmd, PErr> {
        if self.nest >= MAX_PARSE_NEST {
            return Err(PErr::Syntax(b"commands nested too deeply".to_vec()));
        }
        self.nest += 1;
        let r = self.command_inner();
        self.nest -= 1;
        r
    }

    fn command_inner(&mut self) -> Result<Cmd, PErr> {
        let t = self.peek()?.clone();
        let c = match t {
            Tok::Word(ref w) => match &w[..] {
                b"if" => self.if_cmd()?,
                b"while" => self.loop_cmd(false)?,
                b"until" => self.loop_cmd(true)?,
                b"for" => self.for_cmd()?,
                b"case" => self.case_cmd()?,
                b"{" => {
                    self.next()?;
                    let body = self.compound_list(&[b"}"])?;
                    self.eat_kw(b"}")?;
                    Cmd::Group(Box::new(body))
                }
                b"function" => {
                    self.next()?;
                    let name = match self.next()? { Tok::Word(n) => n, _ => return Err(PErr::Syntax(b"bad function name".to_vec())) };
                    if self.is_op(OP_LPAREN)? { self.next()?; self.eat_op(OP_RPAREN)?; }
                    self.linebreak()?;
                    let body = self.command()?;
                    return Ok(Cmd::Func(name, Rc::new(body)));
                }
                b"then" | b"elif" | b"else" | b"fi" | b"do" | b"done" | b"esac" | b"}" | b"in" => {
                    return Err(self.unexpected());
                }
                _ => return self.simple(),
            },
            Tok::Op(OP_LPAREN) => {
                self.next()?;
                let body = self.compound_list(&[])?;
                self.eat_op(OP_RPAREN)?;
                Cmd::Sub(Box::new(body))
            }
            Tok::Op(o) if is_redir_op(o) => return self.simple(),
            Tok::IoNum(_) => return self.simple(),
            _ => return Err(self.unexpected()),
        };
        // Redirections after a compound command.
        let mut redirs = Vec::new();
        loop {
            match self.peek()?.clone() {
                Tok::IoNum(n) => { self.next()?; let r = self.redir(n)?; redirs.push(r); }
                Tok::Op(o) if is_redir_op(o) => { let r = self.redir(-1)?; redirs.push(r); }
                _ => break,
            }
        }
        Ok(if redirs.is_empty() { c } else { Cmd::Redir(Box::new(c), redirs) })
    }

    fn redir(&mut self, fd: i32) -> Result<Redir, PErr> {
        let op = match self.next()? { Tok::Op(o) if is_redir_op(o) => o, _ => return Err(PErr::Syntax(b"bad redirection".to_vec())) };
        let target = match self.next()? {
            Tok::Word(w) => w,
            Tok::Eof => return Err(PErr::Incomplete),
            _ => return Err(PErr::Syntax(b"missing redirection target".to_vec())),
        };
        let fd = if fd >= 0 { fd } else if matches!(op, R_IN | R_HERE | R_HERESTRIP | R_DUPIN | R_RW) { 0 } else { 1 };
        let mut here = None;
        if op == R_HERE || op == R_HERESTRIP {
            let quoted = target.iter().any(|&c| c == b'\'' || c == b'"' || c == b'\\');
            let delim = if quoted { unquote(&target) } else { target.clone() };
            let h = Rc::new(RefCell::new(Here { delim, strip: op == R_HERESTRIP, quoted, body: Vec::new() }));
            self.here.push(h.clone());
            here = Some(h);
        }
        Ok(Redir { fd, op, target, here })
    }

    fn simple(&mut self) -> Result<Cmd, PErr> {
        let mut s = Simple { assigns: Vec::new(), words: Vec::new(), redirs: Vec::new() };
        loop {
            match self.peek()?.clone() {
                Tok::IoNum(n) => { self.next()?; let r = self.redir(n)?; s.redirs.push(r); }
                Tok::Op(o) if is_redir_op(o) => { let r = self.redir(-1)?; s.redirs.push(r); }
                Tok::Word(w) => {
                    self.next()?;
                    if s.words.is_empty() && assign_split(&w).is_some() {
                        s.assigns.push(w);
                    } else {
                        let first = s.words.is_empty() && s.assigns.is_empty() && s.redirs.is_empty();
                        if first && self.is_op(OP_LPAREN)? {
                            // name() compound-command
                            self.next()?;
                            self.eat_op(OP_RPAREN)?;
                            self.linebreak()?;
                            let body = self.command()?;
                            return Ok(Cmd::Func(w, Rc::new(body)));
                        }
                        s.words.push(w);
                    }
                }
                _ => break,
            }
        }
        if s.assigns.is_empty() && s.words.is_empty() && s.redirs.is_empty() {
            return Err(self.unexpected());
        }
        Ok(Cmd::Simple(s))
    }

    fn if_cmd(&mut self) -> Result<Cmd, PErr> {
        self.eat_kw(b"if")?;
        let mut arms = Vec::new();
        let mut els = None;
        loop {
            let cond = self.compound_list(&[b"then"])?;
            self.eat_kw(b"then")?;
            let body = self.compound_list(&[b"elif", b"else", b"fi"])?;
            arms.push((cond, body));
            if self.is_kw(b"elif")? { self.next()?; continue; }
            if self.is_kw(b"else")? {
                self.next()?;
                els = Some(Box::new(self.compound_list(&[b"fi"])?));
            }
            self.eat_kw(b"fi")?;
            break;
        }
        Ok(Cmd::If(arms, els))
    }

    fn loop_cmd(&mut self, until: bool) -> Result<Cmd, PErr> {
        self.next()?;
        let cond = self.compound_list(&[b"do"])?;
        self.eat_kw(b"do")?;
        let body = self.compound_list(&[b"done"])?;
        self.eat_kw(b"done")?;
        Ok(Cmd::Loop(until, Box::new(cond), Box::new(body)))
    }

    fn for_cmd(&mut self) -> Result<Cmd, PErr> {
        self.next()?;
        let name = match self.next()? {
            Tok::Word(w) if is_name(&w) => w,
            Tok::Eof => return Err(PErr::Incomplete),
            _ => return Err(PErr::Syntax(b"bad for loop variable".to_vec())),
        };
        let mut items = None;
        if self.is_op(OP_SEMI)? { self.next()?; }
        self.linebreak()?;
        if self.is_kw(b"in")? {
            self.next()?;
            let mut v = Vec::new();
            loop {
                match self.peek()?.clone() {
                    Tok::Word(w) => { self.next()?; v.push(w); }
                    Tok::Op(OP_SEMI) | Tok::Nl => { self.next()?; break; }
                    _ => return Err(self.unexpected()),
                }
            }
            items = Some(v);
        }
        self.linebreak()?;
        self.eat_kw(b"do")?;
        let body = self.compound_list(&[b"done"])?;
        self.eat_kw(b"done")?;
        Ok(Cmd::For(name, items, Box::new(body)))
    }

    fn case_cmd(&mut self) -> Result<Cmd, PErr> {
        self.next()?;
        let word = match self.next()? {
            Tok::Word(w) => w,
            Tok::Eof => return Err(PErr::Incomplete),
            _ => return Err(PErr::Syntax(b"bad case word".to_vec())),
        };
        self.linebreak()?;
        self.eat_kw(b"in")?;
        self.linebreak()?;
        let mut arms = Vec::new();
        loop {
            if self.is_kw(b"esac")? { self.next()?; break; }
            if self.is_op(OP_LPAREN)? { self.next()?; }
            let mut pats = Vec::new();
            loop {
                match self.next()? {
                    Tok::Word(p) => pats.push(p),
                    Tok::Eof => return Err(PErr::Incomplete),
                    _ => return Err(PErr::Syntax(b"bad case pattern".to_vec())),
                }
                if self.is_op(OP_PIPE)? { self.next()?; } else { break; }
            }
            self.eat_op(OP_RPAREN)?;
            let body = self.compound_list(&[b"esac"])?;
            arms.push((pats, body));
            if self.is_op(OP_DSEMI)? {
                self.next()?;
                self.linebreak()?;
            } else if !self.is_kw(b"esac")? {
                return Err(self.unexpected());
            }
        }
        Ok(Cmd::Case(word, arms))
    }
}

/// Removes quotes and backslashes (for here-document delimiters).
fn unquote(w: &[u8]) -> Bytes {
    let mut out = Vec::new();
    let mut i = 0;
    let mut q = 0u8;
    while i < w.len() {
        let c = w[i];
        if q == 0 && (c == b'\'' || c == b'"') { q = c; }
        else if q != 0 && c == q { q = 0; }
        else if c == b'\\' && q != b'\'' && i + 1 < w.len() { out.push(w[i + 1]); i += 1; }
        else { out.push(c); }
        i += 1;
    }
    out
}

/// True when the text is exactly one simple command (which `sh -c` may run
/// by replacing the shell process).
pub fn single_simple(text: &[u8]) -> bool {
    let mut p = Parser::new(text);
    matches!(p.next_command(), Ok(Some(Cmd::Simple(_)))) && matches!(p.next_command(), Ok(None))
}

/// True when the text ends inside an unfinished command (an open quote,
/// if without fi, a trailing |, a here-document without its end...).
pub fn incomplete(text: &[u8]) -> bool {
    let mut p = Parser::new(text);
    loop {
        match p.next_command() {
            Ok(Some(_)) => {}
            Ok(None) => return false,
            Err(PErr::Incomplete) => return true,
            Err(PErr::Syntax(_)) => return false,
        }
    }
}

// ===========================================================================
// Patterns
// ===========================================================================

/// Matches text against a glob pattern. `lit` marks pattern bytes that came
/// from quotes (always literal); it may be shorter than the pattern.
pub fn pmatch(p: &[u8], lit: &[u8], s: &[u8], fold: bool) -> bool {
    let l = |i: usize| i < lit.len() && lit[i] != 0;
    let eq = |a: u8, b: u8| if fold { a.to_ascii_lowercase() == b.to_ascii_lowercase() } else { a == b };
    let (mut pi, mut si) = (0usize, 0usize);
    let (mut star_p, mut star_s) = (usize::MAX, 0usize);
    loop {
        if pi < p.len() {
            let c = p[pi];
            if c == b'*' && !l(pi) {
                star_p = pi;
                star_s = si;
                pi += 1;
                continue;
            }
            if si < s.len() {
                if c == b'?' && !l(pi) {
                    pi += 1;
                    si += 1;
                    continue;
                }
                if c == b'[' && !l(pi) {
                    if let Some((ok, end)) = bracket(p, lit, pi, s[si], fold) {
                        if ok { pi = end; si += 1; continue; }
                    } else if eq(c, s[si]) {
                        pi += 1; si += 1; continue;
                    }
                } else if c == b'\\' && !l(pi) && pi + 1 < p.len() {
                    if eq(p[pi + 1], s[si]) { pi += 2; si += 1; continue; }
                } else if eq(c, s[si]) {
                    pi += 1;
                    si += 1;
                    continue;
                }
            }
        } else if si == s.len() {
            return true;
        }
        if star_p != usize::MAX && star_s < s.len() {
            star_s += 1;
            si = star_s;
            pi = star_p + 1;
            continue;
        }
        return false;
    }
}

/// Matches one character against the bracket expression at p[i] ('[').
/// Returns (matched, index after the expression), or None if unterminated.
fn bracket(p: &[u8], lit: &[u8], i: usize, c: u8, fold: bool) -> Option<(bool, usize)> {
    let mut j = i + 1;
    let neg = j < p.len() && (p[j] == b'!' || p[j] == b'^');
    if neg { j += 1; }
    let mut ok = false;
    let mut first = true;
    let cc = if fold { c.to_ascii_lowercase() } else { c };
    while j < p.len() {
        let x = p[j];
        if x == b']' && !first { return Some((ok != neg, j + 1)); }
        first = false;
        if x == b'[' && j + 1 < p.len() && p[j + 1] == b':' {
            let start = j + 2;
            let mut k = start;
            while k + 1 < p.len() && !(p[k] == b':' && p[k + 1] == b']') { k += 1; }
            if k + 1 < p.len() {
                let class = &p[start..k];
                let m = match class {
                    b"alpha" => c.is_ascii_alphabetic(),
                    b"digit" => c.is_ascii_digit(),
                    b"alnum" => c.is_ascii_alphanumeric(),
                    b"upper" => c.is_ascii_uppercase(),
                    b"lower" => c.is_ascii_lowercase(),
                    b"space" => c == b' ' || (b'\t'..=b'\r').contains(&c),
                    b"blank" => c == b' ' || c == b'\t',
                    b"punct" => c.is_ascii_punctuation(),
                    b"xdigit" => c.is_ascii_hexdigit(),
                    b"cntrl" => c.is_ascii_control(),
                    b"print" => (0x20..0x7f).contains(&c),
                    b"graph" => (0x21..0x7f).contains(&c),
                    _ => false,
                };
                if m { ok = true; }
                j = k + 2;
                continue;
            }
        }
        let mut lo = x;
        if x == b'\\' && j + 1 < p.len() && !(j < lit.len() && lit[j] != 0) { j += 1; lo = p[j]; }
        let mut hi = lo;
        if j + 2 < p.len() && p[j + 1] == b'-' && p[j + 2] != b']' {
            hi = p[j + 2];
            j += 2;
        }
        j += 1;
        let (lo, hi) = if fold { (lo.to_ascii_lowercase(), hi.to_ascii_lowercase()) } else { (lo, hi) };
        if lo <= cc && cc <= hi { ok = true; }
    }
    None
}

fn has_glob(s: &[u8], lit: &[u8]) -> bool {
    s.iter().enumerate().any(|(i, &c)| (c == b'*' || c == b'?' || c == b'[') && !(i < lit.len() && lit[i] != 0))
}

// ===========================================================================
// Runtime
// ===========================================================================

pub enum Flow {
    Break(u32),
    Continue(u32),
    Return(i32),
    Exit(i32),
    /// An error that stops the current command (a script exits, the
    /// interactive shell goes on with the next command).
    Error(i32),
}

pub type R = Result<i32, Flow>;

pub struct Stat {
    pub dir: bool,
    pub size: u64,
    pub mode: u32,
}

/// What differs between CykShell and /bin/sh.
pub trait Host {
    fn out(&mut self, b: &[u8]);
    fn err(&mut self, b: &[u8]);
    /// Reads one byte of standard input (for `read`).
    fn read_byte(&mut self) -> Option<u8>;
    /// Runs a command that is not a function or a builtin of this module;
    /// `exec` allows replacing the shell process. Returns the exit status
    /// (127 if not found).
    fn run(&mut self, sh: &mut Shell, argv: &[Bytes], env: &[Bytes], exec: bool) -> i32;
    fn pipeline(&mut self, sh: &mut Shell, n: usize, stage: &mut dyn FnMut(&mut Shell, &mut dyn Host, usize) -> i32) -> i32;
    /// Runs f with its standard output collected; returns f's status too.
    fn capture(&mut self, sh: &mut Shell, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> i32) -> (i32, Bytes);
    /// Runs f with redirections applied (kept afterwards when `keep`).
    fn redirect(&mut self, sh: &mut Shell, io: &[Io], keep: bool, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> R) -> R;
    /// Starts f in the background; returns its process id.
    fn background(&mut self, sh: &mut Shell, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> i32) -> i32 {
        f(sh, self.as_dyn());
        0
    }
    fn wait(&mut self, _sh: &mut Shell, _pid: i32) -> i32 { 0 }
    fn list_dir(&mut self, dir: &[u8]) -> Option<Vec<Bytes>>;
    fn stat(&mut self, path: &[u8]) -> Option<Stat>;
    /// mode: 4 read, 2 write, 1 execute.
    fn access(&mut self, path: &[u8], mode: u32) -> bool;
    fn chdir(&mut self, path: &[u8]) -> bool;
    fn getcwd(&mut self) -> Bytes;
    fn read_file(&mut self, path: &[u8]) -> Option<Bytes>;
    /// Where a command comes from: Some(path), or Some("") for a command
    /// built into the host; None if not found.
    fn lookup(&mut self, sh: &Shell, name: &[u8]) -> Option<Bytes>;
    /// Value of a variable the shell has not set (CykShell's defaults).
    fn default_var(&mut self, _name: &[u8]) -> Option<Bytes> { None }
    /// Ctrl+C was pressed. `looping`: a loop is running (a host that has
    /// to poll the keyboard for it may do so only then).
    fn interrupted(&mut self, _looping: bool) -> bool { false }
    fn pid(&mut self) -> i32 { 1 }
    fn isatty(&mut self, _fd: i32) -> bool { false }
    fn max_depth(&self) -> u32 { 200 }
    /// File names compare without case (CykOS file systems do).
    fn fold_case(&self) -> bool { false }
    fn as_dyn(&mut self) -> &mut dyn Host;
}

#[derive(Clone)]
pub struct Var {
    name: Bytes,
    val: Option<Bytes>,
    exported: bool,
    readonly: bool,
}

pub struct Shell {
    pub vars: Vec<Var>,
    funcs: Vec<(Bytes, Rc<Cmd>)>,
    locals: Vec<Vec<(Bytes, Option<Var>)>>,
    /// $0, $1, ...
    pub args: Vec<Bytes>,
    pub status: i32,
    pub last_bg: i32,
    pub name: Bytes,
    pub interactive: bool,
    pub errexit: bool,
    pub nounset: bool,
    pub xtrace: bool,
    pub noglob: bool,
    pub verbose: bool,
    /// Set by the host: the next external command may replace the process.
    pub tail_exec: bool,
    cond: u32,
    depth: u32,
    /// $(...) being expanded around the current command.
    subst_nest: u32,
    loops: u32,
    subst_status: Option<i32>,
    exit_trap: Option<Bytes>,
    getopts_pos: usize,
    getopts_ind: i64,
    rand: u32,
}

const SPECIAL_BUILTINS: &[&[u8]] = &[
    b":", b".", b"break", b"continue", b"eval", b"exec", b"exit", b"export", b"readonly",
    b"return", b"set", b"shift", b"trap", b"unset", b"source", b"local",
];
const BUILTINS: &[&[u8]] = &[
    b"true", b"false", b"echo", b"printf", b"test", b"[", b"cd", b"pwd", b"read", b"type",
    b"command", b"wait", b"getopts",
];

fn flow_status(r: R) -> i32 {
    match r {
        Ok(s) => s,
        Err(Flow::Return(s)) | Err(Flow::Exit(s)) | Err(Flow::Error(s)) => s,
        Err(Flow::Break(_)) | Err(Flow::Continue(_)) => 0,
    }
}

/// Words produced by expansion, with a mask of quoted bytes for globbing.
struct Fields {
    list: Vec<(Bytes, Bytes)>,
    cur: Bytes,
    mask: Bytes,
    live: bool,
    split: bool,
}

impl Fields {
    fn new(split: bool) -> Self { Fields { list: Vec::new(), cur: Vec::new(), mask: Vec::new(), live: false, split } }
    fn push(&mut self, c: u8, quoted: bool) {
        self.cur.push(c);
        self.mask.push(quoted as u8);
    }
    fn quoted(&mut self, s: &[u8]) {
        for &c in s { self.push(c, true); }
        self.live = true;
    }
    fn finish(&mut self) {
        let c = core::mem::take(&mut self.cur);
        let m = core::mem::take(&mut self.mask);
        self.list.push((c, m));
        self.live = false;
    }
    /// The result of an expansion: split on IFS unless quoted.
    fn expansion(&mut self, s: &[u8], quoted: bool, ifs: &[u8]) {
        if quoted || !self.split {
            for &c in s { self.push(c, quoted); }
            if quoted { self.live = true; }
            return;
        }
        for &c in s {
            if ifs.contains(&c) {
                if c == b' ' || c == b'\t' || c == b'\n' {
                    if !self.cur.is_empty() || self.live { self.finish(); }
                } else {
                    self.finish();
                }
            } else {
                self.push(c, false);
            }
        }
    }
    fn end(mut self) -> Vec<(Bytes, Bytes)> {
        if !self.cur.is_empty() || self.live { self.finish(); }
        self.list
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Ctx {
    Plain,
    Dq,
    /// The word of ${x:-word} inside double quotes: quoted, but "..." nests.
    DqWord,
    Here,
}

impl Shell {
    pub fn new(name: &[u8]) -> Self {
        Shell {
            vars: Vec::new(),
            funcs: Vec::new(),
            locals: Vec::new(),
            args: alloc::vec![name.to_vec()],
            status: 0,
            last_bg: 0,
            name: name.to_vec(),
            interactive: false,
            errexit: false,
            nounset: false,
            xtrace: false,
            noglob: false,
            verbose: false,
            tail_exec: false,
            cond: 0,
            depth: 0,
            subst_nest: 0,
            loops: 0,
            subst_status: None,
            exit_trap: None,
            getopts_pos: 1,
            getopts_ind: 1,
            rand: 12345,
        }
    }

    // ---- variables -------------------------------------------------------

    fn find(&self, name: &[u8]) -> Option<usize> {
        self.vars.iter().position(|v| &v.name[..] == name)
    }

    pub fn get(&self, name: &[u8]) -> Option<&[u8]> {
        self.find(name).and_then(|i| self.vars[i].val.as_deref())
    }

    /// Sets a variable; false if it is read-only.
    pub fn set(&mut self, name: &[u8], val: &[u8]) -> bool {
        match self.find(name) {
            Some(i) => {
                if self.vars[i].readonly { return false; }
                self.vars[i].val = Some(val.to_vec());
            }
            None => self.vars.push(Var { name: name.to_vec(), val: Some(val.to_vec()), exported: false, readonly: false }),
        }
        true
    }

    pub fn export(&mut self, name: &[u8], val: Option<&[u8]>) {
        match self.find(name) {
            Some(i) => {
                self.vars[i].exported = true;
                if let Some(v) = val { if !self.vars[i].readonly { self.vars[i].val = Some(v.to_vec()); } }
            }
            None => self.vars.push(Var { name: name.to_vec(), val: val.map(|v| v.to_vec()), exported: true, readonly: false }),
        }
    }

    pub fn unset(&mut self, name: &[u8]) -> bool {
        if let Some(i) = self.find(name) {
            if self.vars[i].readonly { return false; }
            self.vars.remove(i);
        }
        true
    }

    /// Imports NAME=value environment strings as exported variables.
    pub fn import_env(&mut self, entries: &[&[u8]]) {
        for e in entries {
            if let Some(eq) = e.iter().position(|&c| c == b'=') {
                if is_name(&e[..eq]) { self.export(&e[..eq], Some(&e[eq + 1..])); }
            }
        }
    }

    /// The environment for a program: exported variables plus `extra`.
    pub fn environ(&self, extra: &[Bytes]) -> Vec<Bytes> {
        let mut env: Vec<Bytes> = Vec::new();
        for v in &self.vars {
            if let (true, Some(val)) = (v.exported, &v.val) {
                if extra.iter().any(|e| e.len() > v.name.len() && e.starts_with(&v.name) && e[v.name.len()] == b'=') { continue; }
                env.push(cat(&[&v.name, b"=", val]));
            }
        }
        for e in extra { env.push(e.clone()); }
        env
    }

    fn lookup_var(&mut self, h: &mut dyn Host, name: &[u8]) -> Option<Bytes> {
        if let Some(i) = self.find(name) { return self.vars[i].val.clone(); }
        match name {
            b"RANDOM" => {
                self.rand = self.rand.wrapping_mul(1103515245).wrapping_add(12345);
                return Some(itoa(((self.rand >> 16) & 0x7fff) as i64));
            }
            b"IFS" => return None,
            _ => {}
        }
        h.default_var(name)
    }

    fn ifs(&self) -> Bytes {
        match self.find(b"IFS") {
            Some(i) => self.vars[i].val.clone().unwrap_or_default(),
            None => b" \t\n".to_vec(),
        }
    }

    fn flags(&self) -> Bytes {
        let mut f = Vec::new();
        if self.errexit { f.push(b'e'); }
        if self.noglob { f.push(b'f'); }
        if self.interactive { f.push(b'i'); }
        if self.nounset { f.push(b'u'); }
        if self.verbose { f.push(b'v'); }
        if self.xtrace { f.push(b'x'); }
        f
    }

    /// A parameter's value; None when unset.
    fn param(&mut self, h: &mut dyn Host, name: &[u8]) -> Option<Bytes> {
        match name {
            b"?" => Some(itoa(self.status as i64)),
            b"$" => Some(itoa(h.pid() as i64)),
            b"!" => if self.last_bg != 0 { Some(itoa(self.last_bg as i64)) } else { None },
            b"#" => Some(itoa(self.args.len() as i64 - 1)),
            b"-" => Some(self.flags()),
            b"@" | b"*" => {
                if self.args.len() <= 1 { return if name == b"@" { None } else { Some(Vec::new()) }; }
                let ifs = self.ifs();
                let sep = if name == b"*" { ifs.first().copied() } else { Some(b' ') };
                let mut v = Vec::new();
                for (i, a) in self.args[1..].iter().enumerate() {
                    if i > 0 { if let Some(c) = sep { v.push(c); } }
                    v.extend_from_slice(a);
                }
                Some(v)
            }
            _ if !name.is_empty() && name[0].is_ascii_digit() => {
                let n = atoi(name).unwrap_or(0) as usize;
                self.args.get(n).cloned()
            }
            _ => self.lookup_var(h, name),
        }
    }

    fn err_msg(&self, h: &mut dyn Host, parts: &[&[u8]]) {
        let mut v = cat(&[&self.name, b": "]);
        for p in parts { v.extend_from_slice(p); }
        v.push(b'\n');
        h.err(&v);
    }

    // ---- running text ------------------------------------------------------

    /// Runs shell text, command by command, letting break, return, exit and
    /// errors through to the caller.
    /// Runs text (eval, ., $(...), traps). Counts towards the same nesting
    /// limit as function calls: eval and . can recurse without a function.
    pub fn exec_text(&mut self, h: &mut dyn Host, text: &[u8]) -> R {
        if self.depth >= h.max_depth() {
            self.err_msg(h, &[b"eval, . or $(...) nested too deeply"]);
            self.status = 2;
            return Err(Flow::Error(2));
        }
        self.depth += 1;
        let r = self.exec_text_inner(h, text);
        self.depth -= 1;
        r
    }

    fn exec_text_inner(&mut self, h: &mut dyn Host, text: &[u8]) -> R {
        let mut p = Parser::new(text);
        let mut status = 0;
        loop {
            match p.next_command() {
                Ok(Some(c)) => {
                    status = self.exec(h, &c)?;
                    self.status = status;
                }
                Ok(None) => return Ok(status),
                Err(e) => {
                    let msg = match e { PErr::Incomplete => b"unexpected end of file".to_vec(), PErr::Syntax(m) => m };
                    self.err_msg(h, &[b"syntax error: ", &msg]);
                    self.status = 2;
                    return Err(Flow::Error(2));
                }
            }
        }
    }

    /// Runs a script or command line at the top level. Returns Err(code)
    /// when the shell should exit.
    pub fn run(&mut self, h: &mut dyn Host, text: &[u8]) -> Result<i32, i32> {
        let mut p = Parser::new(text);
        loop {
            let c = match p.next_command() {
                Ok(Some(c)) => c,
                Ok(None) => return Ok(self.status),
                Err(e) => {
                    let msg = match e { PErr::Incomplete => b"unexpected end of file".to_vec(), PErr::Syntax(m) => m };
                    self.err_msg(h, &[b"syntax error: ", &msg]);
                    self.status = 2;
                    if self.interactive { return Ok(2); }
                    return Err(2);
                }
            };
            match self.exec(h, &c) {
                Ok(s) => self.status = s,
                Err(Flow::Exit(s)) => { self.status = s; return Err(s); }
                Err(Flow::Error(s)) => {
                    self.status = s;
                    if !self.interactive { return Err(s); }
                }
                Err(Flow::Return(s)) => { self.status = s; return Ok(s); }
                Err(_) => {}
            }
        }
    }

    /// Runs the EXIT trap, if any (call before the shell exits).
    pub fn exit_trap(&mut self, h: &mut dyn Host) {
        if let Some(t) = self.exit_trap.take() {
            let st = self.status;
            let _ = self.exec_text(h, &t);
            self.status = st;
        }
    }

    // ---- commands -------------------------------------------------------

    pub fn exec(&mut self, h: &mut dyn Host, c: &Cmd) -> R {
        match c {
            Cmd::Simple(s) => self.simple(h, s),
            Cmd::Seq(v) => {
                let mut st = 0;
                for c in v {
                    if h.interrupted(self.loops > 0) { return Err(Flow::Error(130)); }
                    st = self.exec(h, c)?;
                    self.status = st;
                }
                Ok(st)
            }
            Cmd::Pipeline(bang, v) => {
                if *bang { self.cond += 1; }
                let r = if v.len() == 1 {
                    self.exec(h, &v[0])
                } else {
                    let cond = self.cond;
                    let st = h.pipeline(self, v.len(), &mut |sh: &mut Shell, h: &mut dyn Host, i: usize| {
                        sh.cond = cond;
                        // A host running stages as processes sets tail_exec:
                        // a simple command may then replace the process.
                        if !matches!(v[i], Cmd::Simple(_)) { sh.tail_exec = false; }
                        flow_status(sh.exec(h, &v[i]))
                    });
                    Ok(st)
                };
                if *bang { self.cond -= 1; }
                let st = r?;
                if *bang { return Ok((st == 0) as i32); }
                self.check_errexit(st)
            }
            Cmd::And(a, b) | Cmd::Or(a, b) => {
                let and = matches!(c, Cmd::And(..));
                self.cond += 1;
                let r = self.exec(h, a);
                self.cond -= 1;
                let st = r?;
                self.status = st;
                if (st == 0) == and { self.exec(h, b) } else { Ok(st) }
            }
            Cmd::Bg(c) => {
                let pid = h.background(self, &mut |sh: &mut Shell, h: &mut dyn Host| flow_status(sh.exec(h, c)));
                self.last_bg = pid;
                Ok(0)
            }
            Cmd::If(arms, els) => {
                for (cond, body) in arms {
                    self.cond += 1;
                    let r = self.exec(h, cond);
                    self.cond -= 1;
                    if r? == 0 { return self.exec(h, body); }
                }
                match els { Some(e) => self.exec(h, e), None => Ok(0) }
            }
            Cmd::Loop(until, cond, body) => {
                let mut st = 0;
                self.loops += 1;
                let r = (|| {
                    loop {
                        if h.interrupted(true) { return Err(Flow::Error(130)); }
                        self.cond += 1;
                        let r = self.exec(h, cond);
                        self.cond -= 1;
                        if (r? == 0) == *until { break; }
                        match self.exec(h, body) {
                            Ok(s) => st = s,
                            Err(Flow::Break(n)) => { if n > 1 { return Err(Flow::Break(n - 1)); } break; }
                            Err(Flow::Continue(n)) => { if n > 1 { return Err(Flow::Continue(n - 1)); } }
                            Err(e) => return Err(e),
                        }
                    }
                    Ok(st)
                })();
                self.loops -= 1;
                r
            }
            Cmd::For(name, items, body) => {
                let list: Vec<Bytes> = match items {
                    Some(ws) => {
                        let mut v = Vec::new();
                        for w in ws { v.extend(self.expand(h, w)?); }
                        v
                    }
                    None => self.args[1..].to_vec(),
                };
                let mut st = 0;
                self.loops += 1;
                let r = (|| {
                    for item in &list {
                        if h.interrupted(true) { return Err(Flow::Error(130)); }
                        if !self.set(name, item) {
                            self.err_msg(h, &[name, b": is read only"]);
                            return Err(Flow::Error(1));
                        }
                        match self.exec(h, body) {
                            Ok(s) => st = s,
                            Err(Flow::Break(n)) => { if n > 1 { return Err(Flow::Break(n - 1)); } break; }
                            Err(Flow::Continue(n)) => { if n > 1 { return Err(Flow::Continue(n - 1)); } }
                            Err(e) => return Err(e),
                        }
                    }
                    Ok(st)
                })();
                self.loops -= 1;
                r
            }
            Cmd::Case(word, arms) => {
                let w = self.expand_str(h, word)?;
                for (pats, body) in arms {
                    for p in pats {
                        let (pb, pm) = self.expand_pattern(h, p)?;
                        if pmatch(&pb, &pm, &w, false) { return self.exec(h, body); }
                    }
                }
                Ok(0)
            }
            Cmd::Group(c) => self.exec(h, c),
            Cmd::Sub(c) => Ok(self.subshell(h, &mut |sh, h| flow_status(sh.exec(h, c)))),
            Cmd::Func(name, body) => {
                match self.funcs.iter().position(|f| f.0 == *name) {
                    Some(i) => self.funcs[i].1 = body.clone(),
                    None => self.funcs.push((name.clone(), body.clone())),
                }
                Ok(0)
            }
            Cmd::Redir(c, rs) => {
                let io = self.resolve(h, rs)?;
                h.redirect(self, &io, false, &mut |sh: &mut Shell, h: &mut dyn Host| sh.exec(h, c))
            }
        }
    }

    fn check_errexit(&self, st: i32) -> R {
        if st != 0 && self.errexit && self.cond == 0 { Err(Flow::Exit(st)) } else { Ok(st) }
    }

    /// Runs f as a subshell: variables, functions, options and the working
    /// directory are restored afterwards.
    pub fn subshell(&mut self, h: &mut dyn Host, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> i32) -> i32 {
        let vars = self.vars.clone();
        let funcs = self.funcs.clone();
        let args = self.args.clone();
        let opts = (self.errexit, self.nounset, self.xtrace, self.noglob);
        let trap = self.exit_trap.take();
        let cwd = h.getcwd();
        let st = f(self, h);
        self.exit_trap(h);
        self.vars = vars;
        self.funcs = funcs;
        self.args = args;
        (self.errexit, self.nounset, self.xtrace, self.noglob) = opts;
        self.exit_trap = trap;
        if h.getcwd() != cwd { h.chdir(&cwd); }
        st
    }

    fn simple(&mut self, h: &mut dyn Host, s: &Simple) -> R {
        self.subst_status = None;
        let mut argv = Vec::new();
        for w in &s.words { argv.extend(self.expand(h, w)?); }
        let mut assigns = Vec::new();
        for a in &s.assigns {
            let eq = assign_split(a).unwrap();
            let v = self.expand_word(h, &a[eq + 1..], Ctx::Plain, true)?;
            if argv.is_empty() {
                // Plain assignments take effect one after another.
                if !self.set(&a[..eq], &v) {
                    self.err_msg(h, &[&a[..eq], b": is read only"]);
                    return Err(Flow::Error(1));
                }
            }
            assigns.push((a[..eq].to_vec(), v));
        }
        let io = self.resolve(h, &s.redirs)?;
        if self.xtrace {
            let mut t = b"+ ".to_vec();
            for (n, v) in &assigns { t.extend_from_slice(n); t.push(b'='); t.extend_from_slice(v); t.push(b' '); }
            for (i, a) in argv.iter().enumerate() { if i > 0 { t.push(b' '); } t.extend_from_slice(a); }
            t.push(b'\n');
            h.err(&t);
        }
        if argv.is_empty() {
            let st = self.subst_status.unwrap_or(0);
            if !io.is_empty() {
                let r = h.redirect(self, &io, false, &mut |_, _| Ok(st))?;
                return self.check_errexit(r);
            }
            return self.check_errexit(st);
        }
        if &argv[0][..] == b"exec" && argv.len() == 1 {
            return h.redirect(self, &io, true, &mut |_, _| Ok(0));
        }
        let r = if io.is_empty() {
            self.dispatch(h, &argv, &assigns)
        } else {
            h.redirect(self, &io, false, &mut |sh: &mut Shell, h: &mut dyn Host| sh.dispatch(h, &argv, &assigns))
        };
        let st = r?;
        self.check_errexit(st)
    }

    fn dispatch(&mut self, h: &mut dyn Host, argv: &[Bytes], assigns: &[(Bytes, Bytes)]) -> R {
        let tail = core::mem::replace(&mut self.tail_exec, false) && self.exit_trap.is_none();
        let name = &argv[0][..];
        if SPECIAL_BUILTINS.contains(&name) {
            for (n, v) in assigns { self.set(n, v); }
            return self.builtin(h, argv);
        }
        let func = self.funcs.iter().find(|f| &f.0[..] == name).map(|f| f.1.clone());
        if func.is_some() || BUILTINS.contains(&name) {
            // Assignments last for this command only.
            let saved: Vec<(Bytes, Option<Var>)> = assigns.iter().map(|(n, _)| (n.clone(), self.find(n).map(|i| self.vars[i].clone()))).collect();
            for (n, v) in assigns { self.set(n, v); }
            let r = match func {
                Some(body) => self.call(h, body, argv),
                None => self.builtin(h, argv),
            };
            for (n, old) in saved.into_iter().rev() {
                match old {
                    Some(var) => match self.find(&n) { Some(i) => self.vars[i] = var, None => self.vars.push(var) },
                    None => { self.find(&n).map(|i| self.vars.remove(i)); }
                }
            }
            return r;
        }
        let env: Vec<Bytes> = assigns.iter().map(|(n, v)| cat(&[n, b"=", v])).collect();
        let st = h.run(self, argv, &env, tail);
        if st == 130 && h.interrupted(false) { return Err(Flow::Error(130)); }
        Ok(st)
    }

    /// Runs a command given as words (a function, builtin or program).
    pub fn run_argv(&mut self, h: &mut dyn Host, argv: &[Bytes]) -> i32 {
        if argv.is_empty() { return 0; }
        flow_status(self.dispatch(h, argv, &[]))
    }

    fn call(&mut self, h: &mut dyn Host, body: Rc<Cmd>, argv: &[Bytes]) -> R {
        if self.depth >= h.max_depth() {
            self.err_msg(h, &[&argv[0], b": function calls nested too deeply"]);
            return Err(Flow::Error(2));
        }
        let mut args = argv.to_vec();
        args[0] = self.args[0].clone();
        let saved = core::mem::replace(&mut self.args, args);
        self.locals.push(Vec::new());
        self.depth += 1;
        let loops = core::mem::replace(&mut self.loops, 0);
        let r = self.exec(h, &body);
        self.loops = loops;
        self.depth -= 1;
        let frame = self.locals.pop().unwrap_or_default();
        for (n, old) in frame.into_iter().rev() {
            match old {
                Some(var) => match self.find(&n) { Some(i) => self.vars[i] = var, None => self.vars.push(var) },
                None => { self.find(&n).map(|i| self.vars.remove(i)); }
            }
        }
        self.args = saved;
        match r {
            Err(Flow::Return(n)) => Ok(n),
            Err(Flow::Break(_)) | Err(Flow::Continue(_)) => Ok(0),
            other => other,
        }
    }

    fn resolve(&mut self, h: &mut dyn Host, rs: &[Redir]) -> Result<Vec<Io>, Flow> {
        let mut io = Vec::new();
        for r in rs {
            if let Some(hd) = &r.here {
                let (body, quoted) = { let b = hd.borrow(); (b.body.clone(), b.quoted) };
                let text = if quoted { body } else { self.expand_word(h, &body, Ctx::Here, false)? };
                io.push(Io { fd: r.fd, kind: IoKind::Here(text) });
                continue;
            }
            let t = self.expand_word(h, &r.target, Ctx::Plain, true)?;
            let kind = match r.op {
                R_IN => IoKind::Read(t),
                R_OUT | R_CLOBBER => IoKind::Write(t),
                R_APPEND => IoKind::Append(t),
                R_RW => IoKind::ReadWrite(t),
                _ => {
                    if &t[..] == b"-" { IoKind::Close } else if let Some(n) = atoi(&t) { IoKind::Dup(n as i32) } else if r.op == R_DUPOUT && r.fd == 1 {
                        // >&file (as csh/bash): both outputs to the file
                        io.push(Io { fd: 1, kind: IoKind::Write(t) });
                        io.push(Io { fd: 2, kind: IoKind::Dup(1) });
                        continue;
                    } else {
                        self.err_msg(h, &[&t, b": bad file descriptor"]);
                        return Err(Flow::Error(1));
                    }
                }
            };
            io.push(Io { fd: r.fd, kind });
        }
        Ok(io)
    }

    // ---- expansion ------------------------------------------------------

    /// Expands a word into fields (splitting and globbing).
    pub fn expand(&mut self, h: &mut dyn Host, w: &[u8]) -> Result<Vec<Bytes>, Flow> {
        let mut f = Fields::new(true);
        self.walk(h, w, Ctx::Plain, &mut f, true)?;
        let fields = f.end();
        let mut out = Vec::new();
        for (s, m) in fields {
            if !self.noglob && has_glob(&s, &m) {
                let mut found = self.glob(h, &s, &m);
                if !found.is_empty() {
                    found.sort_unstable();
                    out.extend(found);
                    continue;
                }
                // No match: the pattern itself, without escapes.
                out.push(strip_escapes(&s, &m));
                continue;
            }
            out.push(s);
        }
        Ok(out)
    }

    /// Expands a word into one string (no splitting or globbing).
    pub fn expand_str(&mut self, h: &mut dyn Host, w: &[u8]) -> Result<Bytes, Flow> {
        self.expand_word(h, w, Ctx::Plain, true)
    }

    fn expand_word(&mut self, h: &mut dyn Host, w: &[u8], ctx: Ctx, tilde: bool) -> Result<Bytes, Flow> {
        let mut f = Fields::new(false);
        self.walk(h, w, ctx, &mut f, tilde)?;
        let mut v = Vec::new();
        for (i, (s, _)) in f.end().into_iter().enumerate() {
            if i > 0 { v.push(b' '); }
            v.extend(s);
        }
        Ok(v)
    }

    fn expand_pattern(&mut self, h: &mut dyn Host, w: &[u8]) -> Result<(Bytes, Bytes), Flow> {
        let mut f = Fields::new(false);
        self.walk(h, w, Ctx::Plain, &mut f, true)?;
        let mut s = Vec::new();
        let mut m = Vec::new();
        for (i, (a, b)) in f.end().into_iter().enumerate() {
            if i > 0 { s.push(b' '); m.push(1); }
            s.extend(a);
            m.extend(b);
        }
        Ok((s, m))
    }

    fn walk(&mut self, h: &mut dyn Host, w: &[u8], ctx: Ctx, f: &mut Fields, tilde: bool) -> Result<(), Flow> {
        let q = ctx != Ctx::Plain;
        let mut i = 0;
        if tilde && ctx == Ctx::Plain && w.first() == Some(&b'~') {
            let mut j = 1;
            while j < w.len() && w[j] != b'/' && w[j] != b':' { j += 1; }
            if j == 1 {
                let home = self.lookup_var(h, b"HOME").unwrap_or_default();
                f.quoted(&home);
                i = 1;
            }
        }
        while i < w.len() {
            let c = w[i];
            match c {
                b'\'' if ctx == Ctx::Plain => {
                    let mut j = i + 1;
                    while j < w.len() && w[j] != b'\'' { j += 1; }
                    f.quoted(&w[i + 1..j.min(w.len())]);
                    i = j + 1;
                }
                b'"' if ctx == Ctx::Plain || ctx == Ctx::DqWord => {
                    let mut p = Parser::new(w);
                    p.pos = i + 1;
                    let _ = p.skip_dq();
                    let end = p.pos.min(w.len());
                    let inner = &w[i + 1..if end > i + 1 { end - 1 } else { i + 1 }];
                    let zero_at = (inner == b"$@" || inner == b"${@}") && self.args.len() <= 1;
                    self.walk(h, inner, Ctx::Dq, f, false)?;
                    if !zero_at { f.live = true; }
                    i = end;
                }
                b'\\' => {
                    if i + 1 >= w.len() { f.push(b'\\', q); i += 1; continue; }
                    let n = w[i + 1];
                    match ctx {
                        Ctx::Plain => { f.push(n, true); f.live = true; }
                        Ctx::Dq | Ctx::DqWord => if matches!(n, b'$' | b'`' | b'"' | b'\\') { f.push(n, true) } else if n == b'\n' {} else { f.push(b'\\', true); f.push(n, true); },
                        Ctx::Here => if matches!(n, b'$' | b'`' | b'\\') { f.push(n, true) } else if n == b'\n' {} else { f.push(b'\\', true); f.push(n, true); },
                    }
                    i += 2;
                }
                b'`' => {
                    let mut p = Parser::new(w);
                    p.pos = i + 1;
                    let _ = p.skip_bq();
                    let end = p.pos.min(w.len());
                    let raw = &w[i + 1..if end > i + 1 && w[end - 1] == b'`' { end - 1 } else { end }];
                    let mut cmd = Vec::new();
                    let mut k = 0;
                    while k < raw.len() {
                        if raw[k] == b'\\' && k + 1 < raw.len() && matches!(raw[k + 1], b'$' | b'`' | b'\\') {
                            cmd.push(raw[k + 1]);
                            k += 2;
                        } else {
                            cmd.push(raw[k]);
                            k += 1;
                        }
                    }
                    let out = self.command_subst(h, &cmd);
                    let ifs = self.ifs();
                    f.expansion(&out, q, &ifs);
                    i = end;
                }
                b'$' => i = self.dollar(h, w, i, ctx, f)?,
                _ => {
                    f.push(c, q);
                    i += 1;
                }
            }
        }
        Ok(())
    }

    fn command_subst(&mut self, h: &mut dyn Host, cmd: &[u8]) -> Bytes {
        if self.subst_nest >= MAX_SUBST_NEST {
            self.err_msg(h, &[b"$(...) nested too deeply"]);
            self.subst_status = Some(2);
            self.status = 2;
            return Vec::new();
        }
        let cmd = cmd.to_vec();
        self.subst_nest += 1;
        let (status, mut out) = h.capture(self, &mut |sh: &mut Shell, h: &mut dyn Host| flow_status(sh.exec_text(h, &cmd)));
        self.subst_nest -= 1;
        self.subst_status = Some(status);
        self.status = status;
        while out.last() == Some(&b'\n') { out.pop(); }
        out
    }

    /// Expands the $ construct at w[i]; returns the index after it.
    fn dollar(&mut self, h: &mut dyn Host, w: &[u8], i: usize, ctx: Ctx, f: &mut Fields) -> Result<usize, Flow> {
        let q = ctx != Ctx::Plain;
        let n = if i + 1 < w.len() { w[i + 1] } else { 0 };
        let ifs = self.ifs();
        if n == b'(' {
            let mut p = Parser::new(w);
            p.pos = i;
            let _ = p.skip_dollar();
            let end = p.pos.min(w.len());
            if i + 2 < w.len() && w[i + 2] == b'(' && end >= i + 5 && w[end - 2] == b')' {
                let expr = self.expand_word(h, &w[i + 3..end - 2], Ctx::Here, false)?;
                let v = match self.arith(h, &expr) {
                    Ok(v) => v,
                    Err(m) => {
                        self.err_msg(h, &[b"arithmetic: ", &m]);
                        return Err(Flow::Error(1));
                    }
                };
                f.expansion(&itoa(v), q, &ifs);
            } else {
                let inner = &w[i + 2..if end > i + 2 { end - 1 } else { i + 2 }];
                let out = self.command_subst(h, inner);
                f.expansion(&out, q, &ifs);
            }
            return Ok(end);
        }
        if n == b'{' {
            let mut p = Parser::new(w);
            p.pos = i;
            let _ = p.skip_dollar();
            let end = p.pos.min(w.len());
            let inner = &w[i + 2..if end > i + 2 { end - 1 } else { i + 2 }];
            self.param_expr(h, inner, ctx, f)?;
            return Ok(end);
        }
        if is_name_start(n) {
            let mut j = i + 1;
            while j < w.len() && is_name_char(w[j]) { j += 1; }
            let name = &w[i + 1..j];
            let v = self.param(h, name);
            self.check_unset(h, name, &v)?;
            f.expansion(&v.unwrap_or_default(), q, &ifs);
            return Ok(j);
        }
        if n.is_ascii_digit() || matches!(n, b'?' | b'$' | b'!' | b'#' | b'-' | b'*' | b'@') {
            let name = [n];
            self.simple_param(h, &name, ctx, f)?;
            return Ok(i + 2);
        }
        f.push(b'$', q);
        Ok(i + 1)
    }

    fn check_unset(&mut self, h: &mut dyn Host, name: &[u8], v: &Option<Bytes>) -> Result<(), Flow> {
        if v.is_none() && self.nounset && name != b"@" && name != b"*" {
            self.err_msg(h, &[name, b": parameter not set"]);
            return Err(Flow::Error(1));
        }
        Ok(())
    }

    /// $name, ${name}: with "$@" and $@ producing separate fields.
    fn simple_param(&mut self, h: &mut dyn Host, name: &[u8], ctx: Ctx, f: &mut Fields) -> Result<(), Flow> {
        let q = ctx != Ctx::Plain;
        let ifs = self.ifs();
        if name == b"@" || (name == b"*" && !q) {
            let args = self.args[1..].to_vec();
            for (k, a) in args.iter().enumerate() {
                if k > 0 {
                    if q { f.finish(); } else if f.split { if !f.cur.is_empty() || f.live { f.finish(); } } else { f.push(b' ', false); }
                }
                f.expansion(a, q, &ifs);
            }
            return Ok(());
        }
        let v = self.param(h, name);
        self.check_unset(h, name, &v)?;
        f.expansion(&v.unwrap_or_default(), q, &ifs);
        Ok(())
    }

    fn param_expr(&mut self, h: &mut dyn Host, e: &[u8], ctx: Ctx, f: &mut Fields) -> Result<(), Flow> {
        let q = ctx != Ctx::Plain;
        let ifs = self.ifs();
        // ${#name}
        if e.len() > 1 && e[0] == b'#' && (is_name(&e[1..]) || (e.len() == 2 && !matches!(e[1], b'-' | b'=' | b'?' | b'+')) || e[1..].iter().all(|c| c.is_ascii_digit())) {
            let name = &e[1..];
            let len = if name == b"@" || name == b"*" { self.args.len() - 1 } else {
                let v = self.param(h, name);
                self.check_unset(h, name, &v)?;
                v.map(|v| v.len()).unwrap_or(0)
            };
            f.expansion(&itoa(len as i64), q, &ifs);
            return Ok(());
        }
        let mut j = 0;
        if j < e.len() && is_name_start(e[j]) {
            while j < e.len() && is_name_char(e[j]) { j += 1; }
        } else if j < e.len() && e[j].is_ascii_digit() {
            while j < e.len() && e[j].is_ascii_digit() { j += 1; }
        } else if j < e.len() && matches!(e[j], b'?' | b'$' | b'!' | b'#' | b'-' | b'*' | b'@') {
            j += 1;
        }
        let name = &e[..j];
        if name.is_empty() {
            self.err_msg(h, &[b"${", e, b"}: bad substitution"]);
            return Err(Flow::Error(1));
        }
        let rest = &e[j..];
        if rest.is_empty() { return self.simple_param(h, name, ctx, f); }
        let colon = rest[0] == b':' && rest.len() > 1 && matches!(rest[1], b'-' | b'=' | b'?' | b'+');
        let op_at = if colon { 1 } else { 0 };
        let op = rest[op_at];
        let word = &rest[op_at + 1..];
        let val = self.param(h, name);
        let use_word = |v: &Option<Bytes>| match v { None => true, Some(s) => colon && s.is_empty() };
        match op {
            b'-' | b'=' | b'?' | b'+' if colon || rest[0] != b':' => {
                match op {
                    b'-' => if use_word(&val) { self.walk(h, word, if q { Ctx::DqWord } else { Ctx::Plain }, f, true)?; } else { self.simple_param(h, name, ctx, f)?; },
                    b'=' => {
                        if use_word(&val) {
                            let v = self.expand_word(h, word, if q { Ctx::DqWord } else { Ctx::Plain }, true)?;
                            if !is_name(name) || !self.set(name, &v) {
                                self.err_msg(h, &[name, b": cannot assign"]);
                                return Err(Flow::Error(1));
                            }
                            f.expansion(&v, q, &ifs);
                        } else {
                            self.simple_param(h, name, ctx, f)?;
                        }
                    }
                    b'?' => {
                        if use_word(&val) {
                            let m = self.expand_word(h, word, Ctx::Dq, true)?;
                            let m = if m.is_empty() { b"parameter null or not set".to_vec() } else { m };
                            self.err_msg(h, &[name, b": ", &m]);
                            return Err(Flow::Error(1));
                        }
                        self.simple_param(h, name, ctx, f)?;
                    }
                    _ => if !use_word(&val) { self.walk(h, word, if q { Ctx::DqWord } else { Ctx::Plain }, f, true)?; },
                }
                Ok(())
            }
            b'%' | b'#' => {
                let longest = word.first() == Some(&op);
                let pat = if longest { &word[1..] } else { word };
                let (pb, pm) = self.expand_pattern(h, pat)?;
                self.check_unset(h, name, &val)?;
                let v = val.unwrap_or_default();
                let r = if op == b'#' { strip_prefix(&v, &pb, &pm, longest) } else { strip_suffix(&v, &pb, &pm, longest) };
                f.expansion(r, q, &ifs);
                Ok(())
            }
            b'/' => {
                let all = word.first() == Some(&b'/');
                let body = if all { &word[1..] } else { word };
                // split at an unescaped '/'
                let mut k = 0;
                while k < body.len() && body[k] != b'/' { if body[k] == b'\\' { k += 1; } k += 1; }
                let (pat, rep) = if k < body.len() { (&body[..k], &body[k + 1..]) } else { (body, &b""[..]) };
                let (mut pb, mut pm) = self.expand_pattern(h, pat)?;
                let rep = self.expand_word(h, rep, Ctx::Dq, true)?;
                let anchor = if pb.first() == Some(&b'#') && pm.first() == Some(&0) { 1 } else if pb.first() == Some(&b'%') && pm.first() == Some(&0) { 2 } else { 0 };
                if anchor != 0 { pb.remove(0); pm.remove(0); }
                let v = val.unwrap_or_default();
                let r = replace(&v, &pb, &pm, &rep, all, anchor);
                f.expansion(&r, q, &ifs);
                Ok(())
            }
            b'^' | b',' => {
                // ${x^^} ${x,,} (all), ${x^} ${x,} (first character)
                let v = val.unwrap_or_default();
                let all = word.first() == Some(&op);
                let r: Bytes = v.iter().enumerate().map(|(k, &c)| {
                    if k > 0 && !all { c } else if op == b'^' { c.to_ascii_uppercase() } else { c.to_ascii_lowercase() }
                }).collect();
                f.expansion(&r, q, &ifs);
                Ok(())
            }
            b':' => {
                // ${name:offset[:length]}
                let v = val.unwrap_or_default();
                let mut parts = word.splitn(2, |&c| c == b':');
                let off_s = self.expand_word(h, parts.next().unwrap_or(b""), Ctx::Here, false)?;
                let off = self.arith(h, &off_s).unwrap_or(0);
                let len = match parts.next() {
                    Some(l) => { let l = self.expand_word(h, l, Ctx::Here, false)?; Some(self.arith(h, &l).unwrap_or(0)) }
                    None => None,
                };
                let n = v.len() as i64;
                let start = if off < 0 { (n + off).max(0) } else { off.min(n) };
                let end = match len { Some(l) if l < 0 => (n + l).max(start), Some(l) => (start + l).min(n), None => n };
                f.expansion(&v[start as usize..end as usize], q, &ifs);
                Ok(())
            }
            _ => {
                self.err_msg(h, &[b"${", e, b"}: bad substitution"]);
                Err(Flow::Error(1))
            }
        }
    }

    // ---- globbing ---------------------------------------------------------

    fn glob(&mut self, h: &mut dyn Host, s: &[u8], m: &[u8]) -> Vec<Bytes> {
        let fold = h.fold_case();
        let abs = s.first() == Some(&b'/');
        let mut paths: Vec<Bytes> = alloc::vec![if abs { b"/".to_vec() } else { Vec::new() }];
        let mut i = if abs { 1 } else { 0 };
        while i < s.len() {
            let mut j = i;
            while j < s.len() && s[j] != b'/' { j += 1; }
            let comp = &s[i..j];
            let cm = &m[i..j];
            let last = j >= s.len();
            let mut next = Vec::new();
            if comp.is_empty() {
                i = j + 1;
                continue;
            }
            if has_glob(comp, cm) {
                for p in &paths {
                    let dir: &[u8] = if p.is_empty() { b"." } else { p };
                    if let Some(mut names) = h.list_dir(dir) {
                        names.sort_unstable();
                        for n in names {
                            if n == b"." || n == b".." { continue; }
                            if n.first() == Some(&b'.') && comp.first() != Some(&b'.') { continue; }
                            if pmatch(comp, cm, &n, fold) {
                                let full = if p.is_empty() { n.clone() } else if p.ends_with(b"/") { cat(&[p, &n]) } else { cat(&[p, b"/", &n]) };
                                if !last {
                                    if !h.stat(&full).map(|s| s.dir).unwrap_or(false) { continue; }
                                }
                                next.push(full);
                            }
                        }
                    }
                }
            } else {
                let lit = strip_escapes(comp, cm);
                for p in &paths {
                    let full = if p.is_empty() { lit.clone() } else if p.ends_with(b"/") { cat(&[p, &lit]) } else { cat(&[p, b"/", &lit]) };
                    if last && h.stat(&full).is_none() { continue; }
                    next.push(full);
                }
            }
            paths = next;
            if paths.is_empty() { break; }
            i = j + 1;
            if j < s.len() && j + 1 == s.len() {
                // trailing slash: keep directories only
                paths.retain(|p| h.stat(p).map(|s| s.dir).unwrap_or(false));
                for p in paths.iter_mut() { p.push(b'/'); }
            }
        }
        paths
    }

    // ---- arithmetic ---------------------------------------------------------

    pub fn arith(&mut self, h: &mut dyn Host, s: &[u8]) -> Result<i64, Bytes> {
        let mut a = Arith { s, p: 0, depth: 0, nest: 0 };
        let v = self.a_comma(h, &mut a, false)?;
        a.ws();
        if a.p < s.len() { return Err(cat(&[b"syntax error near '", &s[a.p..], b"'"])); }
        Ok(v)
    }

    fn a_var(&mut self, h: &mut dyn Host, name: &[u8], depth: u32) -> Result<i64, Bytes> {
        let v = self.lookup_var(h, name).unwrap_or_default();
        let t = trim(&v);
        if t.is_empty() { return Ok(0); }
        if let Some(n) = parse_num(t) { return Ok(n); }
        if depth > 20 { return Err(cat(&[name, b": expression recursion"])); }
        let mut a = Arith { s: t, p: 0, depth: depth + 1, nest: 0 };
        let r = self.a_comma(h, &mut a, false)?;
        Ok(r)
    }

    fn a_comma(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        let mut v = self.a_assign(h, a, skip)?;
        while a.eat(b",") { v = self.a_assign(h, a, skip)?; }
        Ok(v)
    }

    fn a_assign(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        if a.nest >= MAX_ARITH_NEST { return Err(b"expression nested too deeply".to_vec()); }
        a.nest += 1;
        let r = self.a_assign_inner(h, a, skip);
        a.nest -= 1;
        r
    }

    fn a_assign_inner(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        a.ws();
        let save = a.p;
        if a.p < a.s.len() && is_name_start(a.s[a.p]) {
            let mut j = a.p;
            while j < a.s.len() && is_name_char(a.s[j]) { j += 1; }
            let name = a.s[a.p..j].to_vec();
            a.p = j;
            a.ws();
            const OPS: &[&[u8]] = &[b"<<=", b">>=", b"+=", b"-=", b"*=", b"/=", b"%=", b"&=", b"^=", b"|=", b"="];
            for op in OPS {
                if a.s[a.p..].starts_with(op) && !(op == b"=" && a.s[a.p..].starts_with(b"==")) {
                    a.p += op.len();
                    let rhs = self.a_assign(h, a, skip)?;
                    if skip { return Ok(0); }
                    let cur = if op.len() > 1 { self.a_var(h, &name, a.depth)? } else { 0 };
                    let v = match op[0] {
                        b'=' => rhs,
                        b'+' => cur.wrapping_add(rhs),
                        b'-' => cur.wrapping_sub(rhs),
                        b'*' => cur.wrapping_mul(rhs),
                        b'/' | b'%' => {
                            if rhs == 0 { return Err(b"division by zero".to_vec()); }
                            let (quotient, remainder) = wrapping_div_rem_i64(cur, rhs);
                            if op[0] == b'/' { quotient } else { remainder }
                        }
                        b'<' => cur.wrapping_shl(rhs as u32),
                        b'>' => cur.wrapping_shr(rhs as u32),
                        b'&' => cur & rhs,
                        b'^' => cur ^ rhs,
                        _ => cur | rhs,
                    };
                    if !self.set(&name, &itoa(v)) { return Err(cat(&[&name, b": is read only"])); }
                    return Ok(v);
                }
            }
            a.p = save;
        }
        self.a_ternary(h, a, skip)
    }

    fn a_ternary(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        let c = self.a_binary(h, a, 1, skip)?;
        if a.eat(b"?") {
            let x = self.a_assign(h, a, skip || c == 0)?;
            if !a.eat(b":") { return Err(b"expected ':'".to_vec()); }
            let y = self.a_assign(h, a, skip || c != 0)?;
            return Ok(if c != 0 { x } else { y });
        }
        Ok(c)
    }

    fn a_binary(&mut self, h: &mut dyn Host, a: &mut Arith, min: u8, skip: bool) -> Result<i64, Bytes> {
        let mut left = self.a_unary(h, a, skip)?;
        loop {
            a.ws();
            let r = &a.s[a.p..];
            let (op, prec, len): (&[u8], u8, usize) = if r.starts_with(b"||") { (b"||", 1, 2) }
                else if r.starts_with(b"&&") { (b"&&", 2, 2) }
                else if r.starts_with(b"|") && !r.starts_with(b"|=") { (b"|", 3, 1) }
                else if r.starts_with(b"^") && !r.starts_with(b"^=") { (b"^", 4, 1) }
                else if r.starts_with(b"&") && !r.starts_with(b"&=") { (b"&", 5, 1) }
                else if r.starts_with(b"==") { (b"==", 6, 2) }
                else if r.starts_with(b"!=") { (b"!=", 6, 2) }
                else if r.starts_with(b"<<") && !r.starts_with(b"<<=") { (b"<<", 8, 2) }
                else if r.starts_with(b">>") && !r.starts_with(b">>=") { (b">>", 8, 2) }
                else if r.starts_with(b"<=") { (b"<=", 7, 2) }
                else if r.starts_with(b">=") { (b">=", 7, 2) }
                else if r.starts_with(b"<") { (b"<", 7, 1) }
                else if r.starts_with(b">") { (b">", 7, 1) }
                else if r.starts_with(b"+") && !r.starts_with(b"+=") && !r.starts_with(b"++") { (b"+", 9, 1) }
                else if r.starts_with(b"-") && !r.starts_with(b"-=") && !r.starts_with(b"--") { (b"-", 9, 1) }
                else if r.starts_with(b"*") && !r.starts_with(b"*=") { (b"*", 10, 1) }
                else if r.starts_with(b"/") && !r.starts_with(b"/=") { (b"/", 10, 1) }
                else if r.starts_with(b"%") && !r.starts_with(b"%=") { (b"%", 10, 1) }
                else { return Ok(left); };
            if prec < min { return Ok(left); }
            a.p += len;
            if op == b"&&" || op == b"||" {
                let short = if op == b"&&" { left == 0 } else { left != 0 };
                let right = self.a_binary(h, a, prec + 1, skip || short)?;
                left = if op == b"&&" { (left != 0 && right != 0) as i64 } else { (left != 0 || right != 0) as i64 };
                continue;
            }
            let right = self.a_binary(h, a, prec + 1, skip)?;
            left = match op {
                b"|" => left | right,
                b"^" => left ^ right,
                b"&" => left & right,
                b"==" => (left == right) as i64,
                b"!=" => (left != right) as i64,
                b"<" => (left < right) as i64,
                b">" => (left > right) as i64,
                b"<=" => (left <= right) as i64,
                b">=" => (left >= right) as i64,
                b"<<" => left.wrapping_shl(right as u32),
                b">>" => left.wrapping_shr(right as u32),
                b"+" => left.wrapping_add(right),
                b"-" => left.wrapping_sub(right),
                b"*" => left.wrapping_mul(right),
                _ => {
                    if right == 0 { if skip { 0 } else { return Err(b"division by zero".to_vec()); } }
                    else {
                        let (quotient, remainder) = wrapping_div_rem_i64(left, right);
                        if op == b"/" { quotient } else { remainder }
                    }
                }
            };
        }
    }

    fn a_unary(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        if a.nest >= MAX_ARITH_NEST { return Err(b"expression nested too deeply".to_vec()); }
        a.nest += 1;
        let r = self.a_unary_inner(h, a, skip);
        a.nest -= 1;
        r
    }

    fn a_unary_inner(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        a.ws();
        if a.eat(b"++") || a.eat(b"--") {
            let inc = a.s[a.p - 1] == b'+';
            a.ws();
            let mut j = a.p;
            while j < a.s.len() && is_name_char(a.s[j]) { j += 1; }
            if j == a.p { return Err(b"++/-- needs a variable".to_vec()); }
            let name = a.s[a.p..j].to_vec();
            a.p = j;
            if skip { return Ok(0); }
            let v = self.a_var(h, &name, a.depth)? + if inc { 1 } else { -1 };
            self.set(&name, &itoa(v));
            return Ok(v);
        }
        if a.eat(b"!") { return Ok((self.a_unary(h, a, skip)? == 0) as i64); }
        if a.eat(b"~") { return Ok(!self.a_unary(h, a, skip)?); }
        if a.eat(b"-") { return Ok(self.a_unary(h, a, skip)?.wrapping_neg()); }
        if a.eat(b"+") { return self.a_unary(h, a, skip); }
        self.a_primary(h, a, skip)
    }

    fn a_primary(&mut self, h: &mut dyn Host, a: &mut Arith, skip: bool) -> Result<i64, Bytes> {
        a.ws();
        if a.eat(b"(") {
            let v = self.a_comma(h, a, skip)?;
            if !a.eat(b")") { return Err(b"expected ')'".to_vec()); }
            return Ok(v);
        }
        let start = a.p;
        if a.p < a.s.len() && a.s[a.p].is_ascii_digit() {
            while a.p < a.s.len() && (a.s[a.p].is_ascii_alphanumeric() || a.s[a.p] == b'#') { a.p += 1; }
            return parse_num(&a.s[start..a.p]).ok_or_else(|| cat(&[b"bad number '", &a.s[start..a.p], b"'"]));
        }
        if a.p < a.s.len() && is_name_start(a.s[a.p]) {
            while a.p < a.s.len() && is_name_char(a.s[a.p]) { a.p += 1; }
            let name = a.s[start..a.p].to_vec();
            a.ws();
            if a.s[a.p..].starts_with(b"++") || a.s[a.p..].starts_with(b"--") {
                let inc = a.s[a.p] == b'+';
                a.p += 2;
                if skip { return Ok(0); }
                let v = self.a_var(h, &name, a.depth)?;
                self.set(&name, &itoa(v + if inc { 1 } else { -1 }));
                return Ok(v);
            }
            if skip { return Ok(0); }
            return self.a_var(h, &name, a.depth);
        }
        if a.p >= a.s.len() { return Err(b"missing operand".to_vec()); }
        Err(cat(&[b"syntax error near '", &a.s[a.p..], b"'"]))
    }

    // ---- builtins -----------------------------------------------------------

    pub fn is_builtin(name: &[u8]) -> bool {
        SPECIAL_BUILTINS.contains(&name) || BUILTINS.contains(&name)
    }

    fn builtin(&mut self, h: &mut dyn Host, argv: &[Bytes]) -> R {
        let a: Vec<&[u8]> = argv.iter().map(|v| &v[..]).collect();
        let n = a.len();
        match a[0] {
            b":" | b"true" => Ok(0),
            b"false" => Ok(1),
            b"echo" => Ok(self.b_echo(h, &a[1..])),
            b"printf" => Ok(self.b_printf(h, &a[1..])),
            b"test" => Ok(self.b_test(h, &a[1..])),
            b"[" => {
                if a[n - 1] != b"]" {
                    self.err_msg(h, &[b"[: missing ']'"]);
                    return Ok(2);
                }
                Ok(self.b_test(h, &a[1..n - 1]))
            }
            b"cd" => Ok(self.b_cd(h, &a[1..])),
            b"pwd" => {
                let mut d = h.getcwd();
                d.push(b'\n');
                h.out(&d);
                Ok(0)
            }
            b"export" | b"readonly" => {
                let ro = a[0] == b"readonly";
                let names: Vec<&[u8]> = a[1..].iter().copied().filter(|x| *x != b"-p").collect();
                if names.is_empty() {
                    let mut out = Vec::new();
                    for v in &self.vars {
                        if (ro && v.readonly) || (!ro && v.exported) {
                            out.extend_from_slice(a[0]);
                            out.push(b' ');
                            out.extend_from_slice(&v.name);
                            if let Some(val) = &v.val { out.push(b'='); out.extend(quote(val)); }
                            out.push(b'\n');
                        }
                    }
                    h.out(&out);
                    return Ok(0);
                }
                let mut st = 0;
                for x in names {
                    let (name, val) = match x.iter().position(|&c| c == b'=') { Some(e) => (&x[..e], Some(&x[e + 1..])), None => (x, None) };
                    if !is_name(name) {
                        self.err_msg(h, &[a[0], b": bad variable name: ", name]);
                        st = 1;
                        continue;
                    }
                    if ro {
                        if let Some(v) = val { if !self.set(name, v) { st = 1; continue; } }
                        match self.find(name) {
                            Some(i) => self.vars[i].readonly = true,
                            None => self.vars.push(Var { name: name.to_vec(), val: None, exported: false, readonly: true }),
                        }
                    } else {
                        self.export(name, val);
                    }
                }
                Ok(st)
            }
            b"unset" => {
                let mut funcs = false;
                let mut st = 0;
                for x in &a[1..] {
                    match *x {
                        b"-f" => funcs = true,
                        b"-v" => funcs = false,
                        _ => {
                            if funcs {
                                self.funcs.retain(|f| &f.0[..] != *x);
                            } else if !self.unset(x) {
                                self.err_msg(h, &[b"unset: ", x, b": is read only"]);
                                st = 1;
                            }
                        }
                    }
                }
                Ok(st)
            }
            b"set" => self.b_set(h, &a[1..]),
            b"shift" => {
                let k = if n > 1 { atoi(a[1]).unwrap_or(-1) } else { 1 };
                if k < 0 || k as usize > self.args.len() - 1 {
                    self.err_msg(h, &[b"shift: can't shift that many"]);
                    return Ok(1);
                }
                self.args.drain(1..1 + k as usize);
                Ok(0)
            }
            b"exit" => {
                let code = if n > 1 { atoi(a[1]).unwrap_or(2) as i32 & 0xff } else { self.status };
                Err(Flow::Exit(code))
            }
            b"return" => {
                let code = if n > 1 { atoi(a[1]).unwrap_or(2) as i32 & 0xff } else { self.status };
                Err(Flow::Return(code))
            }
            b"break" | b"continue" => {
                let k = if n > 1 { atoi(a[1]).unwrap_or(1).max(1) as u32 } else { 1 };
                if self.loops == 0 { return Ok(0); }
                let k = k.min(self.loops);
                Err(if a[0] == b"break" { Flow::Break(k) } else { Flow::Continue(k) })
            }
            b"local" => {
                if self.locals.is_empty() {
                    self.err_msg(h, &[b"local: not in a function"]);
                    return Ok(1);
                }
                for x in &a[1..] {
                    let (name, val) = match x.iter().position(|&c| c == b'=') { Some(e) => (&x[..e], Some(&x[e + 1..])), None => (*x, None) };
                    if !is_name(name) { continue; }
                    let old = self.find(name).map(|i| self.vars[i].clone());
                    let frame = self.locals.last_mut().unwrap();
                    if !frame.iter().any(|(n, _)| &n[..] == name) { frame.push((name.to_vec(), old.clone())); }
                    match val {
                        Some(v) => { self.set(name, v); }
                        None => if old.is_none() { self.vars.push(Var { name: name.to_vec(), val: None, exported: false, readonly: false }); },
                    }
                }
                Ok(0)
            }
            b"read" => Ok(self.b_read(h, &a[1..])),
            b"eval" => {
                let mut text = Vec::new();
                for (i, x) in a[1..].iter().enumerate() { if i > 0 { text.push(b' '); } text.extend_from_slice(x); }
                self.exec_text(h, &text)
            }
            b"." | b"source" => {
                if n < 2 {
                    self.err_msg(h, &[a[0], b": filename argument required"]);
                    return Ok(2);
                }
                let text = match self.find_source(h, a[1]) {
                    Some(t) => t,
                    None => {
                        self.err_msg(h, &[a[0], b": ", a[1], b": not found"]);
                        return Err(Flow::Error(1));
                    }
                };
                let saved = if n > 2 {
                    let mut args = alloc::vec![self.args[0].clone()];
                    for x in &a[2..] { args.push(x.to_vec()); }
                    Some(core::mem::replace(&mut self.args, args))
                } else { None };
                let r = self.exec_text(h, &text);
                if let Some(s) = saved { self.args = s; }
                match r { Err(Flow::Return(s)) => Ok(s), other => other }
            }
            b"exec" => {
                if n == 1 { return Ok(0); }
                let st = h.run(self, &argv[1..], &[], self.exit_trap.is_none());
                Err(Flow::Exit(st))
            }
            b"type" | b"command" => self.b_type(h, &a),
            b"trap" => {
                if n == 1 {
                    if let Some(t) = &self.exit_trap {
                        let s = cat(&[b"trap -- ", &quote(t), b" EXIT\n"]);
                        h.out(&s);
                    }
                    return Ok(0);
                }
                let (action, sigs) = if a[1] == b"--" { (a.get(2).copied(), if n > 3 { &a[3..] } else { &a[n..] }) } else { (Some(a[1]), &a[2..]) };
                for s in sigs {
                    if *s == b"EXIT" || *s == b"0" {
                        self.exit_trap = match action { Some(b"-") | None => None, Some(t) => Some(t.to_vec()) };
                    }
                }
                Ok(0)
            }
            b"wait" => {
                let pid = if n > 1 { atoi(a[1]).unwrap_or(-1) as i32 } else { -1 };
                Ok(h.wait(self, pid))
            }
            b"getopts" => Ok(self.b_getopts(h, &a[1..])),
            _ => Ok(127),
        }
    }

    fn find_source(&mut self, h: &mut dyn Host, name: &[u8]) -> Option<Bytes> {
        if name.contains(&b'/') { return h.read_file(name); }
        if let Some(path) = self.lookup_var(h, b"PATH") {
            for dir in path.split(|&c| c == b':') {
                if dir.is_empty() { continue; }
                let p = cat(&[dir, b"/", name]);
                if h.stat(&p).map(|s| !s.dir).unwrap_or(false) { return h.read_file(&p); }
            }
        }
        h.read_file(name)
    }

    fn b_echo(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        let mut nl = true;
        let mut esc = false;
        let mut i = 0;
        while i < a.len() {
            let x = a[i];
            if x.len() >= 2 && x[0] == b'-' && x[1..].iter().all(|c| matches!(c, b'n' | b'e' | b'E')) {
                for &c in &x[1..] { match c { b'n' => nl = false, b'e' => esc = true, _ => esc = false } }
                i += 1;
            } else {
                break;
            }
        }
        let mut out = Vec::new();
        for (k, x) in a[i..].iter().enumerate() {
            if k > 0 { out.push(b' '); }
            if esc {
                if escapes(x, &mut out) { h.out(&out); return 0; }
            } else {
                out.extend_from_slice(x);
            }
        }
        if nl { out.push(b'\n'); }
        h.out(&out);
        0
    }

    fn b_printf(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        if a.is_empty() {
            self.err_msg(h, &[b"printf: usage: printf format [arguments]"]);
            return 2;
        }
        let fmt = a[0];
        let args = &a[1..];
        let mut ai = 0;
        let mut out = Vec::new();
        let mut st = 0;
        loop {
            let mut used = false;
            let mut i = 0;
            while i < fmt.len() {
                let c = fmt[i];
                if c == b'\\' {
                    let (consumed, stop) = escape_one(&fmt[i..], &mut out, false);
                    i += consumed;
                    if stop { h.out(&out); return st; }
                    continue;
                }
                if c != b'%' { out.push(c); i += 1; continue; }
                i += 1;
                if i < fmt.len() && fmt[i] == b'%' { out.push(b'%'); i += 1; continue; }
                let mut flags = Vec::new();
                while i < fmt.len() && matches!(fmt[i], b'-' | b'+' | b' ' | b'#' | b'0') { flags.push(fmt[i]); i += 1; }
                let mut width: Option<usize> = None;
                if i < fmt.len() && fmt[i] == b'*' {
                    i += 1;
                    let w = args.get(ai).and_then(|x| atoi(x)).unwrap_or(0);
                    ai += 1;
                    used = true;
                    if w < 0 { flags.push(b'-'); }
                    width = Some(w.unsigned_abs() as usize);
                } else {
                    let s = i;
                    while i < fmt.len() && fmt[i].is_ascii_digit() { i += 1; }
                    if i > s { width = atoi(&fmt[s..i]).map(|v| v as usize); }
                }
                let mut prec: Option<usize> = None;
                if i < fmt.len() && fmt[i] == b'.' {
                    i += 1;
                    if i < fmt.len() && fmt[i] == b'*' {
                        i += 1;
                        prec = Some(args.get(ai).and_then(|x| atoi(x)).unwrap_or(0).max(0) as usize);
                        ai += 1;
                        used = true;
                    } else {
                        let s = i;
                        while i < fmt.len() && fmt[i].is_ascii_digit() { i += 1; }
                        prec = Some(atoi(&fmt[s..i]).unwrap_or(0) as usize);
                    }
                }
                while i < fmt.len() && matches!(fmt[i], b'l' | b'h' | b'j' | b'z' | b't' | b'L' | b'q') { i += 1; }
                if i >= fmt.len() { break; }
                let conv = fmt[i];
                i += 1;
                let arg: &[u8] = if ai < args.len() { args[ai] } else { b"" };
                if ai < args.len() { used = true; }
                ai += 1;
                let left = flags.contains(&b'-');
                let body: Bytes = match conv {
                    b's' => { let mut v = arg.to_vec(); if let Some(p) = prec { v.truncate(p); } v }
                    b'b' => { let mut v = Vec::new(); escapes(arg, &mut v); if let Some(p) = prec { v.truncate(p); } v }
                    b'c' => arg.first().map(|&c| alloc::vec![c]).unwrap_or_default(),
                    b'd' | b'i' | b'u' | b'x' | b'X' | b'o' => {
                        let v = match printf_num(arg) {
                            Some(v) => v,
                            None => {
                                self.err_msg(h, &[b"printf: ", arg, b": invalid number"]);
                                st = 1;
                                0
                            }
                        };
                        format_int(v, conv, &flags, prec)
                    }
                    b'f' | b'e' | b'g' | b'E' | b'G' | b'F' => {
                        // No floating point here: whole numbers only.
                        let v = printf_num(arg).unwrap_or(0);
                        let mut s = format_int(v, b'd', &flags, None);
                        if conv == b'f' || conv == b'F' {
                            let p = prec.unwrap_or(6);
                            if p > 0 { s.push(b'.'); for _ in 0..p { s.push(b'0'); } }
                        }
                        s
                    }
                    _ => {
                        self.err_msg(h, &[b"printf: %", &[conv], b": invalid directive"]);
                        h.out(&out);
                        return 1;
                    }
                };
                let w = width.unwrap_or(0);
                if body.len() < w && !left {
                    let zero = flags.contains(&b'0') && !matches!(conv, b's' | b'b' | b'c') && (prec.is_none() || matches!(conv, b'f' | b'F' | b'e' | b'E' | b'g' | b'G'));
                    if zero {
                        let sign = body.first().map(|&c| c == b'-' || c == b'+' || c == b' ').unwrap_or(false);
                        let (s, rest) = if sign { (&body[..1], &body[1..]) } else { (&b""[..], &body[..]) };
                        out.extend_from_slice(s);
                        for _ in body.len()..w { out.push(b'0'); }
                        out.extend_from_slice(rest);
                    } else {
                        for _ in body.len()..w { out.push(b' '); }
                        out.extend_from_slice(&body);
                    }
                } else {
                    out.extend_from_slice(&body);
                    if left { for _ in body.len()..w { out.push(b' '); } }
                }
            }
            if !used || ai >= args.len() { break; }
        }
        h.out(&out);
        st
    }

    fn b_cd(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        let a: Vec<&[u8]> = a.iter().copied().filter(|x| *x != b"-L" && *x != b"-P").collect();
        let mut print = false;
        let target: Bytes = match a.first() {
            None => match self.lookup_var(h, b"HOME") { Some(v) if !v.is_empty() => v, _ => b"/".to_vec() },
            Some(&b"-") => match self.lookup_var(h, b"OLDPWD") {
                Some(v) => { print = true; v }
                None => { self.err_msg(h, &[b"cd: OLDPWD not set"]); return 1; }
            },
            Some(d) => d.to_vec(),
        };
        let old = h.getcwd();
        if !h.chdir(&target) {
            self.err_msg(h, &[b"cd: can't cd to ", &target]);
            return 1;
        }
        let new = h.getcwd();
        self.set(b"OLDPWD", &old);
        self.set(b"PWD", &new);
        if print { let mut v = new; v.push(b'\n'); h.out(&v); }
        0
    }

    fn b_set(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> R {
        if a.is_empty() {
            let mut out = Vec::new();
            let mut vars: Vec<&Var> = self.vars.iter().filter(|v| v.val.is_some()).collect();
            vars.sort_unstable_by(|x, y| x.name.cmp(&y.name));
            for v in vars {
                out.extend_from_slice(&v.name);
                out.push(b'=');
                out.extend(quote(v.val.as_ref().unwrap()));
                out.push(b'\n');
            }
            h.out(&out);
            return Ok(0);
        }
        let mut i = 0;
        while i < a.len() {
            let x = a[i];
            if x == b"--" { i += 1; self.set_args(&a[i..]); return Ok(0); }
            if x.len() >= 2 && (x[0] == b'-' || x[0] == b'+') {
                let on = x[0] == b'-';
                if &x[1..] == b"o" {
                    i += 1;
                    let opt = a.get(i).copied().unwrap_or(b"");
                    match opt {
                        b"errexit" => self.errexit = on,
                        b"nounset" => self.nounset = on,
                        b"xtrace" => self.xtrace = on,
                        b"noglob" => self.noglob = on,
                        b"verbose" => self.verbose = on,
                        _ => {}
                    }
                    i += 1;
                    continue;
                }
                for &c in &x[1..] {
                    match c {
                        b'e' => self.errexit = on,
                        b'u' => self.nounset = on,
                        b'x' => self.xtrace = on,
                        b'f' => self.noglob = on,
                        b'v' => self.verbose = on,
                        b'a' | b'b' | b'C' | b'h' | b'm' | b'n' => {}
                        _ => {
                            self.err_msg(h, &[b"set: illegal option -", &[c]]);
                            return Ok(2);
                        }
                    }
                }
                i += 1;
                continue;
            }
            self.set_args(&a[i..]);
            return Ok(0);
        }
        Ok(0)
    }

    pub fn set_args(&mut self, a: &[&[u8]]) {
        self.args.truncate(1);
        for x in a { self.args.push(x.to_vec()); }
    }

    fn b_read(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        let mut raw = false;
        let mut i = 0;
        while i < a.len() && a[i].first() == Some(&b'-') && a[i].len() > 1 {
            match a[i] {
                b"-r" => raw = true,
                b"-p" => { i += 1; if let Some(p) = a.get(i) { h.err(p); } }
                b"-s" => {}
                b"--" => { i += 1; break; }
                _ => {}
            }
            i += 1;
        }
        let names: Vec<&[u8]> = if i < a.len() { a[i..].to_vec() } else { alloc::vec![b"REPLY" as &[u8]] };
        let mut line = Vec::new();
        let mut lit = Vec::new();
        let mut got = false;
        let mut eof = false;
        loop {
            let c = match h.read_byte() { Some(c) => c, None => { eof = true; break; } };
            got = true;
            if c == b'\n' { break; }
            if c == b'\\' && !raw {
                match h.read_byte() {
                    Some(b'\n') => continue,
                    Some(n) => { line.push(n); lit.push(1); continue; }
                    None => { eof = true; break; }
                }
            }
            line.push(c);
            lit.push(0);
        }
        let ifs = self.ifs();
        let is_ws = |c: u8| c == b' ' || c == b'\t' || c == b'\n';
        let mut pos = 0;
        let skip_ws = |pos: &mut usize| { while *pos < line.len() && lit[*pos] == 0 && ifs.contains(&line[*pos]) && is_ws(line[*pos]) { *pos += 1; } };
        skip_ws(&mut pos);
        for (k, name) in names.iter().enumerate() {
            let last = k + 1 == names.len();
            let start = pos;
            let val: Bytes = if last {
                let mut end = line.len();
                while end > pos && lit[end - 1] == 0 && ifs.contains(&line[end - 1]) && is_ws(line[end - 1]) { end -= 1; }
                pos = line.len();
                line[start..end].to_vec()
            } else {
                while pos < line.len() && !(lit[pos] == 0 && ifs.contains(&line[pos])) { pos += 1; }
                let v = line[start..pos].to_vec();
                if pos < line.len() && !is_ws(line[pos]) { pos += 1; }
                skip_ws(&mut pos);
                v
            };
            if !self.set(name, &val) {
                self.err_msg(h, &[b"read: ", name, b": is read only"]);
                return 2;
            }
        }
        if eof && (!got || line.is_empty()) { 1 } else if eof { 1 } else { 0 }
    }

    fn b_type(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> R {
        let mut i = 1;
        let mut mode = if a[0] == b"type" { b'V' } else { 0 };
        while i < a.len() && a[i].first() == Some(&b'-') && a[i].len() > 1 {
            match a[i] { b"-v" => mode = b'v', b"-V" => mode = b'V', b"-p" => {} , b"--" => { i += 1; break; } _ => {} }
            i += 1;
        }
        if mode == 0 {
            // command name args: run without looking up functions
            if i >= a.len() { return Ok(0); }
            let argv: Vec<Bytes> = a[i..].iter().map(|x| x.to_vec()).collect();
            if Self::is_builtin(a[i]) { return self.builtin(h, &argv); }
            return Ok(h.run(self, &argv, &[], false));
        }
        let mut st = 0;
        let mut out = Vec::new();
        for name in &a[i..] {
            let kind: Option<Bytes> = if KEYWORDS.contains(name) {
                Some(if mode == b'v' { name.to_vec() } else { cat(&[name, b" is a shell keyword"]) })
            } else if self.funcs.iter().any(|f| &f.0[..] == *name) {
                Some(if mode == b'v' { name.to_vec() } else { cat(&[name, b" is a function"]) })
            } else if Self::is_builtin(name) {
                Some(if mode == b'v' { name.to_vec() } else { cat(&[name, b" is a shell builtin"]) })
            } else {
                match h.lookup(self, name) {
                    Some(p) if p.is_empty() => Some(if mode == b'v' { name.to_vec() } else { cat(&[name, b" is a shell builtin"]) }),
                    Some(p) => Some(if mode == b'v' { p } else { cat(&[name, b" is ", &p]) }),
                    None => None,
                }
            };
            match kind {
                Some(k) => { out.extend(k); out.push(b'\n'); }
                None => {
                    st = if mode == b'v' { 1 } else { 127 };
                    if mode == b'V' { self.err_msg(h, &[name, b": not found"]); }
                }
            }
        }
        h.out(&out);
        Ok(st)
    }

    fn b_getopts(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        if a.len() < 2 {
            self.err_msg(h, &[b"getopts: usage: getopts optstring name [args]"]);
            return 2;
        }
        let spec = a[0];
        let var = a[1];
        let args: Vec<Bytes> = if a.len() > 2 { a[2..].iter().map(|x| x.to_vec()).collect() } else { self.args[1..].to_vec() };
        let silent = spec.first() == Some(&b':');
        let mut ind = self.get(b"OPTIND").and_then(atoi).unwrap_or(1).max(1);
        if ind != self.getopts_ind { self.getopts_pos = 1; }
        let done = |sh: &mut Shell, ind: i64| {
            sh.set(b"OPTIND", &itoa(ind));
            sh.getopts_ind = ind;
            sh.getopts_pos = 1;
            sh.set(var, b"?");
            1
        };
        if ind as usize > args.len() { return done(self, ind); }
        let arg = args[ind as usize - 1].clone();
        if self.getopts_pos == 1 {
            if arg == b"--" { return done(self, ind + 1); }
            if arg.len() < 2 || arg[0] != b'-' { return done(self, ind); }
        }
        let c = arg[self.getopts_pos];
        self.getopts_pos += 1;
        let at_end = self.getopts_pos >= arg.len();
        let k = spec.iter().position(|&x| x == c && x != b':');
        let mut result = alloc::vec![c];
        self.unset(b"OPTARG");
        match k {
            None => {
                if silent { self.set(b"OPTARG", &[c]); } else { self.err_msg(h, &[b"illegal option -- ", &[c]]); }
                result = b"?".to_vec();
                if at_end { ind += 1; self.getopts_pos = 1; }
            }
            Some(k) => {
                if spec.get(k + 1) == Some(&b':') {
                    if !at_end {
                        let v = arg[self.getopts_pos..].to_vec();
                        self.set(b"OPTARG", &v);
                        ind += 1;
                    } else if (ind as usize) < args.len() {
                        let v = args[ind as usize].clone();
                        self.set(b"OPTARG", &v);
                        ind += 2;
                    } else {
                        if silent { self.set(b"OPTARG", &[c]); result = b":".to_vec(); } else {
                            self.err_msg(h, &[b"option requires an argument -- ", &[c]]);
                            result = b"?".to_vec();
                        }
                        ind += 1;
                    }
                    self.getopts_pos = 1;
                } else if at_end {
                    ind += 1;
                    self.getopts_pos = 1;
                }
            }
        }
        self.set(b"OPTIND", &itoa(ind));
        self.getopts_ind = ind;
        self.set(var, &result);
        0
    }

    // ---- test -----------------------------------------------------------

    fn b_test(&mut self, h: &mut dyn Host, a: &[&[u8]]) -> i32 {
        let mut i = 0;
        match self.t_or(h, a, &mut i) {
            Ok(v) if i == a.len() => (!v) as i32,
            Ok(_) => { self.err_msg(h, &[b"test: unexpected argument"]); 2 }
            Err(m) => { self.err_msg(h, &[b"test: ", &m]); 2 }
        }
    }

    fn t_or(&mut self, h: &mut dyn Host, a: &[&[u8]], i: &mut usize) -> Result<bool, Bytes> {
        let mut v = self.t_and(h, a, i)?;
        while *i < a.len() && a[*i] == b"-o" { *i += 1; let r = self.t_and(h, a, i)?; v = v || r; }
        Ok(v)
    }

    fn t_and(&mut self, h: &mut dyn Host, a: &[&[u8]], i: &mut usize) -> Result<bool, Bytes> {
        let mut v = self.t_not(h, a, i)?;
        while *i < a.len() && a[*i] == b"-a" { *i += 1; let r = self.t_not(h, a, i)?; v = v && r; }
        Ok(v)
    }

    fn t_not(&mut self, h: &mut dyn Host, a: &[&[u8]], i: &mut usize) -> Result<bool, Bytes> {
        let rest = a.len() - *i;
        if rest > 1 && a[*i] == b"!" && !(rest == 3 && is_binop(a[*i + 1])) {
            *i += 1;
            return Ok(!self.t_not(h, a, i)?);
        }
        self.t_primary(h, a, i)
    }

    fn t_primary(&mut self, h: &mut dyn Host, a: &[&[u8]], i: &mut usize) -> Result<bool, Bytes> {
        let rest = a.len() - *i;
        if rest == 0 { return Err(b"argument expected".to_vec()); }
        if a[*i] == b"(" && !(rest == 3 && is_binop(a[*i + 1])) && rest > 1 {
            *i += 1;
            let v = self.t_or(h, a, i)?;
            if *i >= a.len() || a[*i] != b")" { return Err(b"missing ')'".to_vec()); }
            *i += 1;
            return Ok(v);
        }
        if rest >= 3 && is_binop(a[*i + 1]) {
            let (x, op, y) = (a[*i], a[*i + 1], a[*i + 2]);
            *i += 3;
            return match op {
                b"=" | b"==" => Ok(x == y),
                b"!=" => Ok(x != y),
                b"<" => Ok(x < y),
                b">" => Ok(x > y),
                b"-nt" | b"-ot" | b"-ef" => Ok(false),
                _ => {
                    let xv = atoi(x).ok_or_else(|| cat(&[x, b": integer expression expected"]))?;
                    let yv = atoi(y).ok_or_else(|| cat(&[y, b": integer expression expected"]))?;
                    Ok(match op {
                        b"-eq" => xv == yv,
                        b"-ne" => xv != yv,
                        b"-lt" => xv < yv,
                        b"-le" => xv <= yv,
                        b"-gt" => xv > yv,
                        _ => xv >= yv,
                    })
                }
            };
        }
        if rest >= 2 && a[*i].len() == 2 && a[*i][0] == b'-' && b"efdsrwxnzLhbcpSgukGOt".contains(&a[*i][1]) {
            let op = a[*i][1];
            let x = a[*i + 1];
            *i += 2;
            return Ok(match op {
                b'n' => !x.is_empty(),
                b'z' => x.is_empty(),
                b't' => h.isatty(atoi(x).unwrap_or(-1) as i32),
                b'L' | b'h' | b'b' | b'c' | b'p' | b'S' | b'g' | b'u' | b'k' => false,
                _ => match h.stat(x) {
                    None => false,
                    Some(st) => match op {
                        b'e' | b'O' | b'G' => true,
                        b'f' => !st.dir,
                        b'd' => st.dir,
                        b's' => st.size > 0,
                        b'r' => h.access(x, 4),
                        b'w' => h.access(x, 2),
                        b'x' => h.access(x, 1),
                        _ => false,
                    },
                },
            });
        }
        let v = !a[*i].is_empty();
        *i += 1;
        Ok(v)
    }
}

fn is_binop(s: &[u8]) -> bool {
    matches!(s, b"=" | b"==" | b"!=" | b"<" | b">" | b"-eq" | b"-ne" | b"-lt" | b"-le" | b"-gt" | b"-ge" | b"-nt" | b"-ot" | b"-ef")
}

struct Arith<'a> {
    s: &'a [u8],
    p: usize,
    depth: u32,
    /// Unary operators and parentheses open around the current operand.
    nest: u32,
}

impl<'a> Arith<'a> {
    fn ws(&mut self) {
        while self.p < self.s.len() && matches!(self.s[self.p], b' ' | b'\t' | b'\n' | b'\r') { self.p += 1; }
    }
    fn eat(&mut self, t: &[u8]) -> bool {
        self.ws();
        if self.s[self.p..].starts_with(t) { self.p += t.len(); true } else { false }
    }
}

/// Integer constants: decimal, 0x hex, 0 octal, base#digits.
fn parse_num(s: &[u8]) -> Option<i64> {
    let s = trim(s);
    let (neg, s) = match s.first() { Some(b'-') => (true, &s[1..]), Some(b'+') => (false, &s[1..]), _ => (false, s) };
    if s.is_empty() { return None; }
    let (base, digits) = if let Some(h) = s.iter().position(|&c| c == b'#') {
        (atoi(&s[..h])? as u32, &s[h + 1..])
    } else if s.len() > 2 && s[0] == b'0' && (s[1] == b'x' || s[1] == b'X') {
        (16, &s[2..])
    } else if s.len() > 1 && s[0] == b'0' {
        (8, &s[1..])
    } else {
        (10, s)
    };
    if !(2..=36).contains(&base) || digits.is_empty() { return None; }
    let mut v: i64 = 0;
    for &c in digits {
        let d = (c as char).to_digit(base)?;
        v = v.wrapping_mul(base as i64).wrapping_add(d as i64);
    }
    Some(if neg { -v } else { v })
}

/// printf's numeric arguments: also 'c (a character's code).
fn printf_num(s: &[u8]) -> Option<i64> {
    if s.is_empty() { return Some(0); }
    if s[0] == b'\'' || s[0] == b'"' { return Some(*s.get(1).unwrap_or(&0) as i64); }
    parse_num(s)
}

fn format_int(v: i64, conv: u8, flags: &[u8], prec: Option<usize>) -> Bytes {
    let mut digits = Vec::new();
    let neg = v < 0 && matches!(conv, b'd' | b'i');
    let mut u: u64 = if matches!(conv, b'd' | b'i') { v.unsigned_abs() } else { v as u64 };
    let base = match conv { b'x' | b'X' => 16, b'o' => 8, _ => 10 };
    loop {
        let (quotient, remainder) = div_rem_u64(u, base as u64);
        let d = remainder as u8;
        digits.push(if d < 10 { b'0' + d } else if conv == b'X' { b'A' + d - 10 } else { b'a' + d - 10 });
        u = quotient;
        if u == 0 { break; }
    }
    if let Some(p) = prec { while digits.len() < p { digits.push(b'0'); } }
    let mut out = Vec::new();
    if neg { out.push(b'-'); } else if matches!(conv, b'd' | b'i') && flags.contains(&b'+') { out.push(b'+'); } else if matches!(conv, b'd' | b'i') && flags.contains(&b' ') { out.push(b' '); }
    if flags.contains(&b'#') && v != 0 {
        match conv { b'x' => out.extend_from_slice(b"0x"), b'X' => out.extend_from_slice(b"0X"), b'o' => out.push(b'0'), _ => {} }
    }
    digits.reverse();
    out.extend(digits);
    out
}

/// Applies backslash escapes (echo -e, printf %b); true if \c was seen.
fn escapes(s: &[u8], out: &mut Bytes) -> bool {
    let mut i = 0;
    while i < s.len() {
        if s[i] == b'\\' {
            let (n, stop) = escape_one(&s[i..], out, true);
            if stop { return true; }
            i += n;
        } else {
            out.push(s[i]);
            i += 1;
        }
    }
    false
}

/// One escape at s[0] ('\\'): returns (bytes consumed, stop output).
/// `zero_octal`: \0nnn (echo, %b) rather than \nnn (printf formats).
fn escape_one(s: &[u8], out: &mut Bytes, zero_octal: bool) -> (usize, bool) {
    if s.len() < 2 { out.push(b'\\'); return (1, false); }
    let c = s[1];
    let simple = match c {
        b'n' => Some(b'\n'), b't' => Some(b'\t'), b'r' => Some(b'\r'), b'a' => Some(7), b'b' => Some(8),
        b'f' => Some(12), b'v' => Some(11), b'e' | b'E' => Some(27), b'\\' => Some(b'\\'), b'"' => Some(b'"'),
        b'\'' => Some(b'\''),
        _ => None,
    };
    if let Some(v) = simple { out.push(v); return (2, false); }
    if c == b'c' { return (2, true); }
    if c == b'x' {
        let mut v = 0u32;
        let mut k = 2;
        while k < s.len() && k < 4 && (s[k] as char).is_ascii_hexdigit() { v = v * 16 + (s[k] as char).to_digit(16).unwrap(); k += 1; }
        if k == 2 { out.extend_from_slice(b"\\x"); return (2, false); }
        out.push(v as u8);
        return (k, false);
    }
    if (b'0'..=b'7').contains(&c) {
        let (start, max) = if zero_octal && c == b'0' { (2, 5) } else if zero_octal { out.push(b'\\'); out.push(c); return (2, false); } else { (1, 4) };
        let mut v = 0u32;
        let mut k = start;
        while k < s.len() && k < max && (b'0'..=b'7').contains(&s[k]) { v = v * 8 + (s[k] - b'0') as u32; k += 1; }
        out.push(v as u8);
        return (k, false);
    }
    out.push(b'\\');
    out.push(c);
    (2, false)
}

/// Quotes a value for reuse as shell input.
pub fn quote(v: &[u8]) -> Bytes {
    if !v.is_empty() && v.iter().all(|&c| c.is_ascii_alphanumeric() || b"_-./:=@%+,".contains(&c)) { return v.to_vec(); }
    let mut out = alloc::vec![b'\''];
    for &c in v {
        if c == b'\'' { out.extend_from_slice(b"'\\''"); } else { out.push(c); }
    }
    out.push(b'\'');
    out
}

fn strip_escapes(s: &[u8], m: &[u8]) -> Bytes {
    let mut out = Vec::new();
    let mut i = 0;
    while i < s.len() {
        if s[i] == b'\\' && !(i < m.len() && m[i] != 0) && i + 1 < s.len() { i += 1; }
        out.push(s[i]);
        i += 1;
    }
    out
}

fn strip_prefix<'a>(v: &'a [u8], p: &[u8], m: &[u8], longest: bool) -> &'a [u8] {
    if longest {
        for k in (0..=v.len()).rev() { if pmatch(p, m, &v[..k], false) { return &v[k..]; } }
    } else {
        for k in 0..=v.len() { if pmatch(p, m, &v[..k], false) { return &v[k..]; } }
    }
    v
}

fn strip_suffix<'a>(v: &'a [u8], p: &[u8], m: &[u8], longest: bool) -> &'a [u8] {
    if longest {
        for k in 0..=v.len() { if pmatch(p, m, &v[k..], false) { return &v[..k]; } }
    } else {
        for k in (0..=v.len()).rev() { if pmatch(p, m, &v[k..], false) { return &v[..k]; } }
    }
    v
}

/// ${v/p/r}: anchor 1 = prefix (#), 2 = suffix (%).
fn replace(v: &[u8], p: &[u8], m: &[u8], rep: &[u8], all: bool, anchor: u8) -> Bytes {
    if p.is_empty() { return v.to_vec(); }
    if anchor == 1 {
        for k in (0..=v.len()).rev() { if pmatch(p, m, &v[..k], false) { return cat(&[rep, &v[k..]]); } }
        return v.to_vec();
    }
    if anchor == 2 {
        for k in 0..=v.len() { if pmatch(p, m, &v[k..], false) { return cat(&[&v[..k], rep]); } }
        return v.to_vec();
    }
    let mut out = Vec::new();
    let mut i = 0;
    let mut done = false;
    while i < v.len() {
        if !done {
            let mut hit = None;
            for k in (i + 1..=v.len()).rev() { if pmatch(p, m, &v[i..k], false) { hit = Some(k); break; } }
            if let Some(k) = hit {
                out.extend_from_slice(rep);
                i = k;
                if !all { done = true; }
                continue;
            }
        }
        out.push(v[i]);
        i += 1;
    }
    out
}
