//! /bin/sh: the CykShell command language (src/user/script.rs) as a program,
//! for scripts, make recipes, system(), popen() and the desktop terminal.
//!
//!   sh [-eufxv] -c 'command' [name [args...]]
//!   sh [-eufxv] script [args...]
//!   sh [-eufxv] [-s] [args...]          (commands from standard input)
//!
//! It runs programs with fork and execve and connects pipelines with pipes,
//! through the CykOS C library (it is built with --cfg cykos). Built without
//! that flag it runs on Linux too, which is how the interpreter is tested.
#![no_std]
#![no_main]

extern crate alloc;

mod script;

use alloc::vec::Vec;
use core::ffi::c_void;
use script::{Bytes, Host, Io, IoKind, Shell, Stat, R};

extern "C" {
    fn malloc(n: usize) -> *mut u8;
    fn free(p: *mut u8);
    fn realloc(p: *mut u8, n: usize) -> *mut u8;
    fn fork() -> i32;
    fn execve(path: *const u8, argv: *const *const u8, envp: *const *const u8) -> i32;
    fn waitpid(pid: i32, status: *mut i32, options: i32) -> i32;
    fn pipe(fds: *mut i32) -> i32;
    fn dup2(a: i32, b: i32) -> i32;
    fn close(fd: i32) -> i32;
    fn open(path: *const u8, flags: i32, ...) -> i32;
    fn fcntl(fd: i32, cmd: i32, ...) -> i32;
    fn read(fd: i32, buf: *mut u8, n: usize) -> isize;
    fn write(fd: i32, buf: *const u8, n: usize) -> isize;
    fn chdir(path: *const u8) -> i32;
    fn getcwd(buf: *mut u8, n: usize) -> *mut u8;
    fn access(path: *const u8, mode: i32) -> i32;
    fn stat(path: *const u8, buf: *mut u8) -> i32;
    fn opendir(path: *const u8) -> *mut c_void;
    fn readdir(dir: *mut c_void) -> *const u8;
    fn closedir(dir: *mut c_void) -> i32;
    fn getpid() -> i32;
    fn isatty(fd: i32) -> i32;
    fn ioctl(fd: i32, request: u32, ...) -> i32;
    fn _exit(code: i32) -> !;
    static environ: *const *const u8;
}

// C library constants and structure layouts.
#[cfg(cykos)]
mod sys {
    pub const O_WRONLY: i32 = 0x1;
    pub const O_RDWR: i32 = 0x2;
    pub const O_CREAT: i32 = 0x40;
    pub const O_TRUNC: i32 = 0x200;
    pub const O_APPEND: i32 = 0x400;
    pub const DIRENT_NAME: usize = 5;
    pub const STAT_MODE: usize = 12;
    pub const STAT_SIZE: usize = 28;
    pub const STAT_SIZE_BYTES: usize = 4;
    pub const DEFAULT_PATH: &[u8] = b"/USR/BIN:/BIN";
}
#[cfg(not(cykos))]
mod sys {
    pub const O_WRONLY: i32 = 0x1;
    pub const O_RDWR: i32 = 0x2;
    pub const O_CREAT: i32 = 0x40;
    pub const O_TRUNC: i32 = 0x200;
    pub const O_APPEND: i32 = 0x400;
    pub const DIRENT_NAME: usize = 19;
    pub const STAT_MODE: usize = 24;
    pub const STAT_SIZE: usize = 48;
    pub const STAT_SIZE_BYTES: usize = 8;
    pub const DEFAULT_PATH: &[u8] = b"/usr/bin:/bin";
}
const F_DUPFD: i32 = 0;
const F_SETFD: i32 = 2;

// ---- allocator and panics ----------------------------------------------------

struct LibcAlloc;

unsafe impl core::alloc::GlobalAlloc for LibcAlloc {
    unsafe fn alloc(&self, l: core::alloc::Layout) -> *mut u8 {
        if l.align() <= 8 { return malloc(l.size().max(1)); }
        let raw = malloc(l.size() + l.align());
        if raw.is_null() { return raw; }
        let p = ((raw as usize + l.align()) & !(l.align() - 1)) as *mut u8;
        *(p.sub(1)) = (p as usize - raw as usize) as u8;
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: core::alloc::Layout) {
        if l.align() <= 8 { free(p) } else { free(p.sub(*(p.sub(1)) as usize)) }
    }
    unsafe fn realloc(&self, p: *mut u8, l: core::alloc::Layout, n: usize) -> *mut u8 {
        if l.align() <= 8 { return realloc(p, n.max(1)); }
        let q = self.alloc(core::alloc::Layout::from_size_align_unchecked(n, l.align()));
        if !q.is_null() {
            core::ptr::copy_nonoverlapping(p, q, l.size().min(n));
            self.dealloc(p, l);
        }
        q
    }
}

#[global_allocator]
static ALLOC: LibcAlloc = LibcAlloc;

/// The prebuilt core library refers to the unwinder's personality
/// routine; nothing unwinds here (panics abort).
#[no_mangle]
pub extern "C" fn rust_eh_personality() {}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    put(2, b"sh: internal error\n");
    unsafe { _exit(2) }
}

// ---- helpers ---------------------------------------------------------------

fn put(fd: i32, mut b: &[u8]) {
    while !b.is_empty() {
        let n = unsafe { write(fd, b.as_ptr(), b.len()) };
        if n <= 0 { return; }
        b = &b[n as usize..];
    }
}

fn cstr(b: &[u8]) -> Bytes {
    let mut v = Vec::with_capacity(b.len() + 1);
    v.extend_from_slice(b);
    v.push(0);
    v
}

unsafe fn from_c(p: *const u8) -> Bytes {
    let mut n = 0;
    while *p.add(n) != 0 { n += 1; }
    core::slice::from_raw_parts(p, n).to_vec()
}

fn decode(status: i32) -> i32 {
    if status & 0x7f == 0 { (status >> 8) & 0xff } else { 128 + (status & 0x7f) }
}

fn wait_pid(pid: i32) -> i32 {
    let mut st = 0;
    loop {
        let r = unsafe { waitpid(pid, &mut st, 0) };
        if r == pid { return decode(st); }
        if r < 0 { return 127; }
    }
}

fn stat_path(path: &[u8]) -> Option<Stat> {
    let p = cstr(path);
    let mut buf = [0u8; 160];
    if unsafe { stat(p.as_ptr(), buf.as_mut_ptr()) } != 0 { return None; }
    let rd = |o: usize| u32::from_le_bytes([buf[o], buf[o + 1], buf[o + 2], buf[o + 3]]);
    let mode = rd(sys::STAT_MODE);
    let size = if sys::STAT_SIZE_BYTES == 8 { rd(sys::STAT_SIZE) as u64 | (rd(sys::STAT_SIZE + 4) as u64) << 32 } else { rd(sys::STAT_SIZE) as u64 };
    Some(Stat { dir: mode & 0o170000 == 0o040000, size, mode })
}

fn is_program(path: &[u8]) -> bool {
    let p = cstr(path);
    (unsafe { access(p.as_ptr(), 1) == 0 }) && stat_path(path).map(|s| !s.dir).unwrap_or(false)
}

// ---- the host ----------------------------------------------------------------

struct Sh {
    jobs: Vec<i32>,
    /// Standard input when it is a terminal this shell leads (cykterm's
    /// shell), else -1. The interrupt keys stop every other program on the
    /// terminal; this shell polls for them instead, to stop loops.
    tty: i32,
    /// An interrupt key was typed while the current command line ran.
    intr: bool,
}

const TIOCGPGRP: u32 = 0x540F;
const TIOCCYKINTR: u32 = 0x80045470;

impl Sh {
    /// The number of interrupt keys typed since the last call.
    fn take_interrupts(&self) -> u32 {
        let mut n: u32 = 0;
        if cfg!(cykos) && self.tty >= 0 {
            unsafe { ioctl(self.tty, TIOCCYKINTR, &mut n as *mut u32); }
        }
        n
    }

    /// Starts a new command line: interrupts typed before it do not count.
    fn reset_interrupts(&mut self) {
        self.take_interrupts();
        self.intr = false;
    }
}

impl Sh {
    /// Finds a program on PATH (also as NAME.BIN, the CykOS convention).
    fn find(&self, sh: &Shell, name: &[u8]) -> Option<Bytes> {
        if name.contains(&b'/') {
            if is_program(name) { return Some(name.to_vec()); }
            #[cfg(cykos)]
            {
                let b = script_cat(name, b".BIN");
                if is_program(&b) { return Some(b); }
            }
            return None;
        }
        let path = sh.get(b"PATH").map(|p| p.to_vec()).unwrap_or_else(|| sys::DEFAULT_PATH.to_vec());
        for dir in path.split(|&c| c == b':') {
            let dir: &[u8] = if dir.is_empty() { b"." } else { dir };
            let mut p = script_cat(dir, b"/");
            p.extend_from_slice(name);
            if is_program(&p) { return Some(p); }
            #[cfg(cykos)]
            {
                p.extend_from_slice(b".BIN");
                if is_program(&p) { return Some(p); }
            }
        }
        None
    }

    fn open_io(&self, sh: &mut Shell, io: &Io) -> Result<(), ()> {
        let (path, flags) = match &io.kind {
            IoKind::Read(p) => (p, 0),
            IoKind::Write(p) => (p, sys::O_WRONLY | sys::O_CREAT | sys::O_TRUNC),
            IoKind::Append(p) => (p, sys::O_WRONLY | sys::O_CREAT | sys::O_APPEND),
            IoKind::ReadWrite(p) => (p, sys::O_RDWR | sys::O_CREAT),
            IoKind::Dup(n) => {
                if unsafe { dup2(*n, io.fd) } < 0 {
                    put(2, &script_cat(&sh.name, b": bad file descriptor\n"));
                    return Err(());
                }
                return Ok(());
            }
            IoKind::Close => { unsafe { close(io.fd) }; return Ok(()); }
            IoKind::Here(body) => {
                let mut fds = [0i32; 2];
                if unsafe { pipe(fds.as_mut_ptr()) } != 0 { return Err(()); }
                if body.len() <= 60000 {
                    put(fds[1], body);
                } else {
                    let pid = unsafe { fork() };
                    if pid == 0 {
                        unsafe { close(fds[0]) };
                        put(fds[1], body);
                        unsafe { _exit(0) };
                    }
                }
                unsafe {
                    close(fds[1]);
                    if fds[0] != io.fd { dup2(fds[0], io.fd); close(fds[0]); }
                }
                return Ok(());
            }
        };
        let c = cstr(path);
        let fd = unsafe { open(c.as_ptr(), flags, 0o666) };
        if fd < 0 {
            let mut m = script_cat(&sh.name, b": cannot open ");
            m.extend_from_slice(path);
            m.push(b'\n');
            put(2, &m);
            return Err(());
        }
        if fd != io.fd {
            unsafe { dup2(fd, io.fd); close(fd); }
        }
        Ok(())
    }
}

fn script_cat(a: &[u8], b: &[u8]) -> Bytes {
    let mut v = a.to_vec();
    v.extend_from_slice(b);
    v
}

impl Host for Sh {
    fn out(&mut self, b: &[u8]) { put(1, b); }
    fn err(&mut self, b: &[u8]) { put(2, b); }

    fn read_byte(&mut self) -> Option<u8> {
        let mut c = 0u8;
        if unsafe { read(0, &mut c, 1) } == 1 { Some(c) } else { None }
    }

    fn run(&mut self, sh: &mut Shell, argv: &[Bytes], env: &[Bytes], exec: bool) -> i32 {
        let path = match self.find(sh, &argv[0]) {
            Some(p) => p,
            None => {
                let mut m = script_cat(&sh.name, b": ");
                m.extend_from_slice(&argv[0]);
                m.extend_from_slice(b": not found\n");
                put(2, &m);
                return 127;
            }
        };
        let cargs: Vec<Bytes> = argv.iter().map(|a| cstr(a)).collect();
        let mut aptr: Vec<*const u8> = cargs.iter().map(|a| a.as_ptr()).collect();
        aptr.push(core::ptr::null());
        let cenv: Vec<Bytes> = sh.environ(env).iter().map(|e| cstr(e)).collect();
        let mut eptr: Vec<*const u8> = cenv.iter().map(|e| e.as_ptr()).collect();
        eptr.push(core::ptr::null());
        let cpath = cstr(&path);
        if exec {
            unsafe { execve(cpath.as_ptr(), aptr.as_ptr(), eptr.as_ptr()) };
            let mut m = script_cat(&sh.name, b": cannot run ");
            m.extend_from_slice(&path);
            m.push(b'\n');
            put(2, &m);
            return 126;
        }
        let pid = unsafe { fork() };
        if pid < 0 {
            put(2, &script_cat(&sh.name, b": fork failed\n"));
            return 126;
        }
        if pid == 0 {
            unsafe {
                execve(cpath.as_ptr(), aptr.as_ptr(), eptr.as_ptr());
                let mut m = script_cat(&sh.name, b": cannot run ");
                m.extend_from_slice(&path);
                m.push(b'\n');
                put(2, &m);
                _exit(126);
            }
        }
        wait_pid(pid)
    }

    fn pipeline(&mut self, sh: &mut Shell, n: usize, stage: &mut dyn FnMut(&mut Shell, &mut dyn Host, usize) -> i32) -> i32 {
        let mut pids = Vec::new();
        let mut prev = -1;
        for i in 0..n {
            let mut fds = [-1i32; 2];
            if i + 1 < n && unsafe { pipe(fds.as_mut_ptr()) } != 0 {
                put(2, &script_cat(&sh.name, b": pipe failed\n"));
                break;
            }
            let pid = unsafe { fork() };
            if pid == 0 {
                unsafe {
                    if prev >= 0 { dup2(prev, 0); close(prev); }
                    if fds[1] >= 0 { dup2(fds[1], 1); close(fds[1]); close(fds[0]); }
                }
                sh.tail_exec = true;
                let st = stage(sh, self, i);
                unsafe { _exit(st) };
            }
            unsafe {
                if prev >= 0 { close(prev); }
                if fds[1] >= 0 { close(fds[1]); }
            }
            prev = fds[0];
            if pid > 0 { pids.push(pid); }
        }
        if prev >= 0 { unsafe { close(prev) }; }
        let mut st = 0;
        for p in pids { st = wait_pid(p); }
        st
    }

    fn capture(&mut self, sh: &mut Shell, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> i32) -> (i32, Bytes) {
        let mut fds = [0i32; 2];
        if unsafe { pipe(fds.as_mut_ptr()) } != 0 { return (1, Vec::new()); }
        let pid = unsafe { fork() };
        if pid == 0 {
            unsafe {
                close(fds[0]);
                if fds[1] != 1 { dup2(fds[1], 1); close(fds[1]); }
            }
            sh.tail_exec = false;
            let st = f(sh, self);
            unsafe { _exit(st) };
        }
        unsafe { close(fds[1]) };
        let mut out = Vec::new();
        let mut buf = [0u8; 4096];
        loop {
            let n = unsafe { read(fds[0], buf.as_mut_ptr(), buf.len()) };
            if n <= 0 { break; }
            out.extend_from_slice(&buf[..n as usize]);
        }
        unsafe { close(fds[0]) };
        let st = if pid > 0 { wait_pid(pid) } else { 1 };
        (st, out)
    }

    fn redirect(&mut self, sh: &mut Shell, io: &[Io], keep: bool, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> R) -> R {
        let mut saved: Vec<(i32, i32)> = Vec::new();
        for r in io {
            if !keep {
                let s = unsafe { fcntl(r.fd, F_DUPFD, 10) };
                if s >= 0 { unsafe { fcntl(s, F_SETFD, 1) }; }
                saved.push((r.fd, s));
            }
            if self.open_io(sh, r).is_err() {
                restore(&saved);
                return Ok(1);
            }
        }
        let res = f(sh, self);
        restore(&saved);
        res
    }

    fn background(&mut self, sh: &mut Shell, f: &mut dyn FnMut(&mut Shell, &mut dyn Host) -> i32) -> i32 {
        let pid = unsafe { fork() };
        if pid == 0 {
            sh.tail_exec = true;
            let st = f(sh, self);
            unsafe { _exit(st) };
        }
        if pid > 0 { self.jobs.push(pid); }
        pid
    }

    fn wait(&mut self, _sh: &mut Shell, pid: i32) -> i32 {
        if pid > 0 {
            self.jobs.retain(|&j| j != pid);
            return wait_pid(pid);
        }
        let mut st = 0;
        for j in core::mem::take(&mut self.jobs) { st = wait_pid(j); }
        st
    }

    fn list_dir(&mut self, dir: &[u8]) -> Option<Vec<Bytes>> {
        let c = cstr(dir);
        let d = unsafe { opendir(c.as_ptr()) };
        if d.is_null() { return None; }
        let mut v = Vec::new();
        loop {
            let e = unsafe { readdir(d) };
            if e.is_null() { break; }
            v.push(unsafe { from_c(e.add(sys::DIRENT_NAME)) });
        }
        unsafe { closedir(d) };
        Some(v)
    }

    fn stat(&mut self, path: &[u8]) -> Option<Stat> { stat_path(path) }

    fn access(&mut self, path: &[u8], mode: u32) -> bool {
        let c = cstr(path);
        unsafe { access(c.as_ptr(), mode as i32) == 0 }
    }

    fn chdir(&mut self, path: &[u8]) -> bool {
        let c = cstr(path);
        unsafe { chdir(c.as_ptr()) == 0 }
    }

    fn getcwd(&mut self) -> Bytes {
        let mut buf = [0u8; 1024];
        let p = unsafe { getcwd(buf.as_mut_ptr(), buf.len()) };
        if p.is_null() { return b".".to_vec(); }
        unsafe { from_c(buf.as_ptr()) }
    }

    fn read_file(&mut self, path: &[u8]) -> Option<Bytes> {
        let c = cstr(path);
        let fd = unsafe { open(c.as_ptr(), 0) };
        if fd < 0 { return None; }
        let mut out = Vec::new();
        let mut buf = [0u8; 4096];
        loop {
            let n = unsafe { read(fd, buf.as_mut_ptr(), buf.len()) };
            if n <= 0 { break; }
            out.extend_from_slice(&buf[..n as usize]);
        }
        unsafe { close(fd) };
        Some(out)
    }

    fn lookup(&mut self, sh: &Shell, name: &[u8]) -> Option<Bytes> { self.find(sh, name) }

    fn pid(&mut self) -> i32 { unsafe { getpid() } }
    fn isatty(&mut self, fd: i32) -> bool { unsafe { isatty(fd) != 0 } }
    fn interrupted(&mut self, _looping: bool) -> bool {
        if !self.intr && self.take_interrupts() > 0 {
            self.intr = true;
            put(2, b"\n");
        }
        self.intr
    }
    fn fold_case(&self) -> bool { cfg!(cykos) }
    fn as_dyn(&mut self) -> &mut dyn Host { self }
}

fn restore(saved: &[(i32, i32)]) {
    for &(fd, s) in saved.iter().rev() {
        unsafe {
            if s >= 0 { dup2(s, fd); close(s); } else { close(fd); }
        }
    }
}

// ---- main ----------------------------------------------------------------------

fn prompt(sh: &mut Shell, h: &mut Sh, more: bool) {
    let p = if more { sh.get(b"PS2").map(|v| v.to_vec()).unwrap_or_else(|| b"> ".to_vec()) } else {
        match sh.get(b"PS1") {
            Some(v) => v.to_vec(),
            None => {
                let mut v = b"\x1b[1;34m".to_vec();
                v.extend(h.getcwd());
                v.extend_from_slice(b"\x1b[0m ");
                v.extend_from_slice(if unsafe { access(b"/\0".as_ptr(), 2) } == 0 && is_root() { b"# " } else { b"$ " });
                v
            }
        }
    };
    put(2, &p);
}

fn is_root() -> bool {
    extern "C" { fn getuid() -> u32; }
    unsafe { getuid() == 0 }
}

/// Reads commands from standard input a line at a time (so that the
/// commands can read the rest of it themselves), running each complete one.
fn run_stdin(sh: &mut Shell, h: &mut Sh) -> i32 {
    let mut text: Bytes = Vec::new();
    loop {
        if sh.interactive { prompt(sh, h, !text.is_empty()); }
        let mut line = Vec::new();
        let mut eof = false;
        loop {
            match h.read_byte() {
                Some(b'\n') => { line.push(b'\n'); break; }
                Some(c) => line.push(c),
                None => { eof = true; break; }
            }
        }
        text.extend_from_slice(&line);
        if eof && text.is_empty() { break; }
        if !eof && script::incomplete(&text) { continue; }
        let t = core::mem::take(&mut text);
        h.reset_interrupts();
        if let Err(code) = sh.run(h, &t) {
            sh.status = code;
            break;
        }
        if eof { break; }
    }
    sh.status
}

#[no_mangle]
pub extern "C" fn main(argc: i32, argv: *const *const u8) -> i32 {
    let args: Vec<Bytes> = (0..argc as usize).map(|i| unsafe { from_c(*argv.add(i)) }).collect();
    let mut sh = Shell::new(b"sh");
    let mut h = Sh { jobs: Vec::new(), tty: -1, intr: false };
    if cfg!(cykos) && unsafe { isatty(0) } != 0 {
        let mut leader: i32 = 0;
        if unsafe { ioctl(0, TIOCGPGRP, &mut leader as *mut i32) } == 0 && leader == unsafe { getpid() } {
            h.tty = 0;
        }
    }
    unsafe {
        let mut e = environ;
        let mut env = Vec::new();
        while !e.is_null() && !(*e).is_null() {
            env.push(from_c(*e));
            e = e.add(1);
        }
        let refs: Vec<&[u8]> = env.iter().map(|v| &v[..]).collect();
        sh.import_env(&refs);
    }
    // Called as echo, printf, test, [, true, false or pwd: that builtin.
    let base: Bytes = {
        let a0 = args.first().map(|a| &a[..]).unwrap_or(b"sh");
        let b = &a0[a0.iter().rposition(|&c| c == b'/').map(|k| k + 1).unwrap_or(0)..];
        let mut b: Bytes = b.iter().map(|c| c.to_ascii_lowercase()).collect();
        if b.ends_with(b".bin") { b.truncate(b.len() - 4); }
        b
    };
    if matches!(&base[..], b"echo" | b"printf" | b"test" | b"[" | b"true" | b"false" | b"pwd") {
        let mut argv = alloc::vec![base];
        argv.extend(args[1..].iter().cloned());
        let st = sh.run_argv(&mut h, &argv);
        unsafe { _exit(st) }
    }
    let mut i = 1;
    let mut command: Option<Bytes> = None;
    let mut force_stdin = false;
    let mut force_interactive = false;
    while i < args.len() {
        let a = &args[i];
        if a.len() < 2 || (a[0] != b'-' && a[0] != b'+') { break; }
        if a == b"--" { i += 1; break; }
        let on = a[0] == b'-';
        for &c in &a[1..] {
            match c {
                b'c' => command = Some(Vec::new()),
                b's' => force_stdin = true,
                b'i' => force_interactive = on,
                b'e' => sh.errexit = on,
                b'u' => sh.nounset = on,
                b'x' => sh.xtrace = on,
                b'f' => sh.noglob = on,
                b'v' => sh.verbose = on,
                _ => {}
            }
        }
        i += 1;
    }
    let status;
    if command.is_some() {
        if i >= args.len() {
            put(2, b"sh: -c requires an argument\n");
            return 2;
        }
        let text = args[i].clone();
        i += 1;
        if i < args.len() { sh.args[0] = args[i].clone(); i += 1; }
        let rest: Vec<&[u8]> = args[i..].iter().map(|v| &v[..]).collect();
        sh.set_args(&rest);
        sh.tail_exec = script::single_simple(&text);
        status = match sh.run(&mut h, &text) { Ok(s) | Err(s) => s };
    } else if i < args.len() && !force_stdin {
        let name = args[i].clone();
        let text = match h.read_file(&name) {
            Some(t) => t,
            None => {
                let mut m = b"sh: cannot open ".to_vec();
                m.extend_from_slice(&name);
                m.push(b'\n');
                put(2, &m);
                return 127;
            }
        };
        sh.args[0] = name;
        let rest: Vec<&[u8]> = args[i + 1..].iter().map(|v| &v[..]).collect();
        sh.set_args(&rest);
        status = match sh.run(&mut h, &text) { Ok(s) | Err(s) => s };
    } else {
        let rest: Vec<&[u8]> = args[i..].iter().map(|v| &v[..]).collect();
        sh.set_args(&rest);
        sh.interactive = force_interactive || (unsafe { isatty(0) } != 0 && unsafe { isatty(2) } != 0);
        status = run_stdin(&mut sh, &mut h);
    }
    sh.status = status;
    sh.exit_trap(&mut h);
    unsafe { _exit(sh.status) }
}
