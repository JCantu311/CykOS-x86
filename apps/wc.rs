//! wc - counts the lines, words and bytes of files.
//!
//!   wc [-l] [-w] [-c] [FILE...]
//!
//! With no FILE (or "-") it counts standard input, so it works at the end of
//! a pipeline. -l, -w and -c choose the counts shown (all three by default);
//! with more than one file a total follows.

#![no_std]
#![no_main]

use core::panic::PanicInfo;

mod cykos;
use cykos::*;

static mut BUF: [u8; 16384] = [0; 16384];

#[derive(Clone, Copy, Default)]
struct Counts {
    lines: u32,
    words: u32,
    bytes: u32,
}

/// Counts everything readable from FD.
fn count(fd: u32) -> Result<Counts, i32> {
    let mut c = Counts::default();
    let mut in_word = false;
    let buf = unsafe { &mut *core::ptr::addr_of_mut!(BUF) };
    loop {
        let n = read(fd, buf)?;
        if n == 0 {
            return Ok(c);
        }
        c.bytes = c.bytes.wrapping_add(n as u32);
        for &b in &buf[..n] {
            if b == b'\n' {
                c.lines += 1;
            }
            if b == b' ' || b == b'\t' || b == b'\n' || b == b'\r' || b == 0x0B || b == 0x0C {
                in_word = false;
            } else if !in_word {
                in_word = true;
                c.words += 1;
            }
        }
    }
}

fn put_u32(mut n: u32) {
    let mut digits = [0u8; 10];
    let mut i = digits.len();
    loop {
        i -= 1;
        digits[i] = b'0' + (n % 10) as u8;
        n /= 10;
        if n == 0 {
            break;
        }
    }
    print_bytes(&digits[i..]);
}

fn report(c: &Counts, show: (bool, bool, bool), name: Option<&str>) {
    let mut first = true;
    for (on, value) in [(show.0, c.lines), (show.1, c.words), (show.2, c.bytes)] {
        if on {
            if !first {
                print(" ");
            }
            put_u32(value);
            first = false;
        }
    }
    if let Some(name) = name {
        print(" ");
        print(name);
    }
    print("\n");
}

#[no_mangle]
#[link_section = ".entry"]
pub extern "C" fn main(argc: isize, argv: *const *const u8) -> i32 {
    let args = unsafe { Args::from_raw(argc, argv) };
    let (mut lines, mut words, mut bytes) = (false, false, false);
    let mut first_file = args.len();
    let mut i = 1;
    while i < args.len() {
        let a = args.get(i).unwrap_or("");
        if a == "--" {
            i += 1;
            break;
        }
        if a.len() < 2 || !a.starts_with('-') {
            break;
        }
        for ch in a[1..].chars() {
            match ch {
                'l' => lines = true,
                'w' => words = true,
                'c' | 'm' => bytes = true,
                _ => {
                    print_err("usage: wc [-l] [-w] [-c] [FILE...]\n");
                    return 2;
                }
            }
        }
        i += 1;
    }
    if i < first_file {
        first_file = i;
    }
    let show = if lines || words || bytes { (lines, words, bytes) } else { (true, true, true) };

    if first_file >= args.len() {
        return match count(FD_STDIN) {
            Ok(c) => {
                report(&c, show, None);
                0
            }
            Err(_) => {
                print_err("wc: cannot read standard input\n");
                1
            }
        };
    }

    let mut status = 0;
    let mut total = Counts::default();
    let files = args.len() - first_file;
    for k in first_file..args.len() {
        let name = args.get(k).unwrap_or("");
        let result = if name == "-" {
            count(FD_STDIN)
        } else {
            match open(name, O_RDONLY, 0) {
                Ok(fd) => {
                    let r = count(fd);
                    let _ = close(fd);
                    r
                }
                Err(e) => Err(e),
            }
        };
        match result {
            Ok(c) => {
                report(&c, show, Some(name));
                total.lines += c.lines;
                total.words += c.words;
                total.bytes = total.bytes.wrapping_add(c.bytes);
            }
            Err(_) => {
                print_err("wc: cannot read ");
                print_err(name);
                print_err("\n");
                status = 1;
            }
        }
    }
    if files > 1 {
        report(&total, show, Some("total"));
    }
    status
}

#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    exit(101)
}
