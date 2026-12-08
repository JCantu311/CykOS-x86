#![no_std]
#![no_main]

extern crate alloc;

use alloc::vec::Vec;
use core::panic::PanicInfo;
use script::Host;

mod script;
mod terminal;

/// Rust allocations (the command language's) come from the kernel heap, as
/// kernel-owned memory: they must survive the programs the shell runs.
struct KernelAlloc;

unsafe impl core::alloc::GlobalAlloc for KernelAlloc {
    unsafe fn alloc(&self, layout: core::alloc::Layout) -> *mut u8 {
        if layout.align() <= 8 { return kmalloc(layout.size().max(1)); }
        let raw = kmalloc(layout.size() + layout.align());
        if raw.is_null() { return raw; }
        let p = ((raw as usize + layout.align()) & !(layout.align() - 1)) as *mut u8;
        *p.sub(1) = (p as usize - raw as usize) as u8;
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, layout: core::alloc::Layout) {
        if layout.align() <= 8 { free(p) } else { free(p.sub(*p.sub(1) as usize)) }
    }
}

#[global_allocator]
static ALLOCATOR: KernelAlloc = KernelAlloc;

// Navigation & Special Key Codes
const KEY_UP: u8       = 0x80;
const KEY_DOWN: u8     = 0x81;
const KEY_LEFT: u8     = 0x82;
const KEY_RIGHT: u8    = 0x83;
const KEY_HOME: u8     = 0x84;
const KEY_END: u8      = 0x85;
const KEY_PAGEUP: u8   = 0x86;
const KEY_PAGEDOWN: u8 = 0x87;
const KEY_DELETE: u8   = 0x89;
const SYS_WAIT: u32 = 7;

// Level 1 Kernel & Driver C Function Declarations
extern "C" {
    fn clear_screen();
    fn console_clear();
    #[link_name = "print_char"]
    fn kernel_print_char(c: u8);
    fn print_string(s: *const u8);
    #[link_name = "print_color_string"]
    fn kernel_print_color_string(s: *const u8, color: u8);
    fn get_char() -> u8;
    fn has_key() -> i32;
    fn secwait(seconds: u32);
    /// Flushes file data still in the disk's write cache.
    fn vfs_sync() -> i32;
    fn console_put_cell(x: i32, y: i32, character: u8, attr: u8);
    fn outb(port: u16, data: u8);
    fn outw(port: u16, data: u16);
    fn get_cursor_pos(x: *mut i32, y: *mut i32);
    fn set_cursor_pos(x: i32, y: i32);
    fn vfs_list_directory(path: *const u8, callback: extern "C" fn(*const u8, u32, u8)) -> i32;
    fn vfs_find_file(path: *const u8, output: *mut VfsFile) -> i32;
    fn vfs_delete_file(filename: *const u8) -> i32;
    fn vfs_read_file_by_name(filename: *const u8, buffer: *mut u8, max_bytes: u32) -> i32;
    fn vfs_read_at(file: *const VfsFile, offset: u32, buffer: *mut u8, length: u32) -> i32;
    fn syscall_copy_file(src: *const u8, dst: *const u8) -> i32;
    fn vfs_write_file(filename: *const u8, data: *const u8, size: u32) -> i32;
    fn vfs_mkdir(path: *const u8) -> i32;
    fn vfs_rmdir(path: *const u8) -> i32;
    fn vfs_chdir(path: *const u8) -> i32;
    fn vfs_getcwd(buffer: *mut u8, max_bytes: u32) -> i32;
    fn permissions_uid() -> u32;
    fn permissions_gid() -> u32;
    fn permissions_umask() -> u32;
    fn permissions_set_umask(mask: u32) -> u32;
    fn permissions_get(path: *const u8, mode: *mut u32, uid: *mut u32, gid: *mut u32) -> i32;
    fn permissions_check(path: *const u8, requested: u32) -> i32;
    fn permissions_chmod(path: *const u8, mode: u32) -> i32;
    fn permissions_chown(path: *const u8, uid: u32, gid: u32) -> i32;
    fn permissions_set_uid(uid: u32) -> i32;
    fn permissions_set_gid(gid: u32) -> i32;
    fn permissions_set_identity(uid: u32, gid: u32);
    fn accounts_count() -> u32;
    fn accounts_get(index: u32, name: *mut u8, uid: *mut u32, gid: *mut u32, flags: *mut u32) -> i32;
    fn accounts_lookup(name: *const u8, uid: *mut u32, gid: *mut u32, flags: *mut u32) -> i32;
    fn accounts_create(name: *const u8, uid: u32, gid: u32, flags: u32) -> i32;
    fn accounts_delete(name: *const u8) -> i32;
    fn accounts_set_flags(name: *const u8, flags: u32) -> i32;
    fn accounts_set_password(name: *const u8, password: *const u8) -> i32;
    fn accounts_has_password(name: *const u8) -> i32;
    fn accounts_authenticate(name: *const u8, password: *const u8) -> i32;

    // External user command support (usercmd.c)
    fn exec_user_command(cmd_name: *const u8, args: *const u8) -> i32;
    fn usercmd_set_environment(vars: *const *const u8, count: i32) -> i32;
    fn list_user_commands();

    // Temporary in-memory standard input/output for synchronous pipelines.
    fn syscall_pipe_write(data: *const u8, length: u32) -> u32;
    fn syscall_pipe_read(data: *mut u8, length: u32) -> i32;
    fn sched_list_tasks(out: *mut SchedTaskInfo, max_tasks: i32) -> i32;
    fn net_get_info(out: *mut NetInfo) -> i32;
    fn net_set_config(ip: u32, netmask: u32, gateway: u32) -> i32;
    fn net_dhcp() -> i32;
    fn net_ping(dst_ip: u32, seq: u16, timeout_ms: u32, rtt_ms_out: *mut u32) -> i32;
    fn net_ping_ex(dst_ip: u32, seq: u16, timeout_ms: u32, result: *mut PingResult) -> i32;
    fn net_resolve(name: *const u8, out_ip: *mut u32) -> i32;
    fn msecwait(ms: u32);
    fn calloc(count: usize, size: usize) -> *mut u8;
    fn kmalloc(size: usize) -> *mut u8;
    fn free(p: *mut u8);
    fn syscall_pipe_get_state(state: *mut PipeState);
    fn syscall_pipe_set_state(state: *const PipeState);
    fn syscall_write_stderr(data: *const u8, length: u32);
    fn syscall_spool_create(limit: u32) -> *mut SpoolRaw;
    fn syscall_spool_destroy(spool: *mut SpoolRaw);
    fn syscall_spool_length(spool: *const SpoolRaw) -> u32;
    fn syscall_spool_full(spool: *const SpoolRaw) -> i32;
    fn syscall_spool_read(spool: *const SpoolRaw, offset: u32, out: *mut u8, n: u32) -> u32;
    fn syscall_spool_write_file(path: *const u8, spool: *const SpoolRaw, append: i32) -> i32;
    fn usercmd_last_status() -> i32;
}

// Large shell work buffers live on the kernel heap to keep the kernel's BSS
// (0x100000-0x180000 on BIOS boots) and the UEFI kernel small. They are allocated
// (zeroed) on first use; each name expands to the corresponding field.
#[repr(C)]
struct ShellBuffers {
    line: [u8; LINE_MAX],
    history: [[u8; LINE_MAX]; MAX_HISTORY],
    file: [u8; 32768],
    less_lines: [u32; 1024],
}
static mut SHELL_BUFFERS: *mut ShellBuffers = core::ptr::null_mut();

unsafe fn shell_buffers() -> *mut ShellBuffers {
    if SHELL_BUFFERS.is_null() {
        SHELL_BUFFERS = calloc(1, core::mem::size_of::<ShellBuffers>()) as *mut ShellBuffers;
        if SHELL_BUFFERS.is_null() {
            print_string(b"shell: out of memory for work buffers\n\0".as_ptr());
            loop { core::arch::asm!("hlt"); }
        }
    }
    SHELL_BUFFERS
}
macro_rules! SHELL_FILE_BUF { () => { (&mut (*shell_buffers()).file) } }
macro_rules! LINE_BUF { () => { (&mut (*shell_buffers()).line) } }
macro_rules! HISTORY { () => { (&mut (*shell_buffers()).history) } }
macro_rules! LESS_LINE_STARTS { () => { (&mut (*shell_buffers()).less_lines) } }

/// Mirrors net_ping_result_t in src/kernel/net.h.
#[repr(C)]
#[derive(Copy, Clone)]
struct PingResult {
    status: i32,
    rtt_ms: u32,
    ttl: u32,
    from_ip: u32,
    icmp_type: i32,
    icmp_code: i32,
}

#[repr(C)]
#[derive(Copy, Clone)]
struct NetInfo {
    available: i32,
    link_up: i32,
    mac: [u8; 6],
    ip: u32,
    netmask: u32,
    gateway: u32,
    dns: u32,
    rx_packets: u32,
    tx_packets: u32,
    hw_name: [u8; 32],
}

#[repr(C)]
#[derive(Copy, Clone)]
struct SchedTaskInfo {
    pid: u32,
    state: u32,
    name: [u8; 24],
    total_ticks: u32,
}

// Panic Handler for freestanding environment
#[panic_handler]
fn panic(info: &PanicInfo) -> ! {
    puts(b"\n[KERNEL PANIC] CykShell crashed");
    if let Some(at) = info.location() {
        puts(b" at ");
        puts(at.file().as_bytes());
        puts(b":");
        print_u32(at.line());
    }
    puts(b".\n");
    loop {
        unsafe {
            core::arch::asm!("hlt");
        }
    }
}

// Low-Level I/O Helpers
static mut PIPE_CAPTURE_ACTIVE: bool = false;

fn print_char(c: u8) {
    unsafe {
        if PIPE_CAPTURE_ACTIVE {
            syscall_pipe_write(&c as *const u8, 1);
        } else {
            kernel_print_char(c);
        }
    }
}

fn print_color_string(s: *const u8, color: u8) {
    if s.is_null() {
        return;
    }
    unsafe {
        if PIPE_CAPTURE_ACTIVE {
            let mut index = 0;
            while *s.add(index) != 0 {
                syscall_pipe_write(s.add(index), 1);
                index += 1;
            }
        } else {
            kernel_print_color_string(s, color);
        }
    }
}

fn puts(s: &[u8]) {
    for &b in s {
        unsafe {
            print_char(b);
        }
    }
}

fn puts_color(s: &[u8], color: u8) {
    for &b in s {
        unsafe {
            let null_term = [b, 0];
            print_color_string(null_term.as_ptr(), color);
        }
    }
}

fn print_u32(mut n: u32) {
    if n == 0 {
        unsafe { print_char(b'0'); }
        return;
    }
    let mut buf = [0u8; 10];
    let mut idx = 0;
    while n > 0 {
        buf[idx] = b'0' + (n % 10) as u8;
        n /= 10;
        idx += 1;
    }
    while idx > 0 {
        idx -= 1;
        unsafe { print_char(buf[idx]); }
    }
}

const HEX_CHARS: &[u8; 16] = b"0123456789ABCDEF";

fn print_hex_byte(b: u8) {
    let hi = ((b >> 4) & 0x0F) as usize;
    let lo = (b & 0x0F) as usize;
    unsafe {
        print_char(HEX_CHARS[hi]);
        print_char(HEX_CHARS[lo]);
    }
}

fn print_hex_u32(val: u32) {
    print_hex_byte(((val >> 24) & 0xFF) as u8);
    print_hex_byte(((val >> 16) & 0xFF) as u8);
    print_hex_byte(((val >> 8) & 0xFF) as u8);
    print_hex_byte((val & 0xFF) as u8);
}

fn bytes_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut i = 0;
    while i < a.len() {
        if a[i] != b[i] {
            return false;
        }
        i += 1;
    }
    true
}

// Bounds-safe trimming of ASCII whitespace without slice arithmetic
fn trim_slice<'a>(mut s: &'a [u8]) -> &'a [u8] {
    while let Some((&first, rest)) = s.split_first() {
        if first == b' ' || first == b'\t' || first == b'\r' || first == b'\n' {
            s = rest;
        } else {
            break;
        }
    }
    while let Some((&last, rest)) = s.split_last() {
        if last == b' ' || last == b'\t' || last == b'\r' || last == b'\n' {
            s = rest;
        } else {
            break;
        }
    }
    s
}

// =========================================================================
// Command Registry & Handlers (Scalable Command Architecture)
// =========================================================================

pub struct Command {
    pub name: &'static [u8],
    pub description: &'static [u8],
    pub handler: fn(&[u8]),
}

// Built-in Command: clear (Linux compatible screen clear)
fn cmd_clear(_args: &[u8]) {
    unsafe {
        console_clear();
    }
}

// Callback invoked for each directory entry by Level 1 FAT16 driver
static mut DIR_FILE_COUNT: u32 = 0;

extern "C" fn dir_entry_callback(name_ptr: *const u8, size: u32, is_dir: u8) {
    if name_ptr.is_null() {
        return;
    }

    unsafe {
        DIR_FILE_COUNT += 1;
        let mut len = 0;
        while *name_ptr.add(len) != 0 && len < 13 {
            print_char(*name_ptr.add(len));
            len += 1;
        }
        while len < 16 {
            print_char(b' ');
            len += 1;
        }
    }

    if is_dir != 0 {
        puts(b"<DIR>\n");
    } else {
        print_u32(size);
        puts(b" bytes\n");
    }
}

// Built-in Command: dir (MS-DOS compatible directory listing)
fn cmd_dir(_args: &[u8]) {
    puts(b"\n Volume in root is CYKOS_DISK\n");
    puts(b" Directory of ");
    let mut buf = [0u8; 128];
    let len = unsafe { vfs_getcwd(buf.as_mut_ptr(), 128) };
    if len > 0 {
        let ulen = len as usize;
        for i in 0..ulen {
            unsafe { print_char(buf[i]); }
        }
    } else {
        puts(b"/");
    }
    puts(b"\n\n");

    unsafe {
        DIR_FILE_COUNT = 0;
        if vfs_list_directory(core::ptr::null(), dir_entry_callback) < 0 {
            puts(b"Directory read failed.\n");
            return;
        }
    }

    puts(b"\n               ");
    unsafe { print_u32(DIR_FILE_COUNT); }
    puts(b" File(s)\n\n");
}

// Built-in Command: reboot (Linux compatible system reboot)
fn cmd_reboot(_args: &[u8]) {
    puts(b"\nRebooting CykOS...\n");
    unsafe {
        vfs_sync();
        secwait(1);

        // 1. Standard 8042 PS/2 controller CPU RESET pulse
        outb(0x64, 0xFE);

        // 2. Fallback: Triple fault via invalid IDT
        core::arch::asm!(
            "lidt [{}]",
            "int3",
            in(reg) 0,
            options(noreturn)
        );
    }
}

// Built-in Command: shutdown (Linux compatible system poweroff)
fn cmd_shutdown(_args: &[u8]) {
    puts(b"\nShutting down CykOS...\n");
    unsafe {
        vfs_sync();
        secwait(3);

        // 1. QEMU ACPI poweroff port
        outw(0x604, 0x2000);

        // 2. Bochs / VirtualBox / older QEMU poweroff port
        outw(0xB004, 0x2000);

        // 3. APM poweroff port
        outw(0x4004, 0x3400);

        // 4. Hardware fallback
        puts(b"It is now safe to turn off your computer.\n");
        loop {
            core::arch::asm!("cli", "hlt");
        }
    }
}

// Built-in Command: rm / del (Delete file from FAT16)
fn cmd_rm(args: &[u8]) {
    let filename = trim_slice(args);
    if filename.is_empty() {
        puts(b"Usage: rm <filename>\n");
        return;
    }

    let mut fname_buf = [0u8; 64];
    let len = if filename.len() < 63 { filename.len() } else { 63 };
    let mut i = 0;
    while i < len {
        fname_buf[i] = filename[i];
        i += 1;
    }
    fname_buf[len] = 0;

    let res = unsafe { vfs_delete_file(fname_buf.as_ptr()) };
    if res != 0 { fail(); }
    if res == 0 {
        puts(b"Deleted file: ");
        puts(filename);
        puts(b"\n");
    } else if res == -3 {
        puts(b"rm: file not found: ");
        puts(filename);
        puts(b"\n");
    } else if res == -4 {
        puts(b"rm: cannot delete directory: ");
        puts(filename);
        puts(b"\n");
    } else {
        puts(b"rm: failed to delete file.\n");
    }
}

// Exit status of the last built-in command ($?): 0 unless it called fail().
static mut BUILTIN_STATUS: i32 = 0;

fn fail() {
    unsafe { BUILTIN_STATUS = 1; }
}

// Built-in Command: touch (Create or touch an empty file)
fn cmd_touch(args: &[u8]) {
    let filename = trim_slice(args);
    if filename.is_empty() {
        puts(b"Usage: touch <filename>\n");
        return;
    }

    let mut fname_buf = [0u8; 64];
    let len = if filename.len() < 63 { filename.len() } else { 63 };
    let mut i = 0;
    while i < len {
        fname_buf[i] = filename[i];
        i += 1;
    }
    fname_buf[len] = 0;

    unsafe {
        let mut existing = core::mem::MaybeUninit::<VfsFile>::uninit();
        if vfs_find_file(fname_buf.as_ptr(), existing.as_mut_ptr()) != 0 {
            let dummy = 0u8;
            let res = vfs_write_file(fname_buf.as_ptr(), &dummy, 0);
            if res == 0 {
                puts(b"Created: ");
                puts(filename);
                puts(b"\n");
            } else {
                fail();
                puts(b"touch: failed to create file.\n");
            }
        } else {
            puts(b"touch: file already exists: ");
            puts(filename);
            puts(b"\n");
        }
    }
}

// Built-in Command: cp (Copy file)
fn cmd_cp(args: &[u8]) {
    let trimmed = trim_slice(args);
    if trimmed.is_empty() {
        puts(b"Usage: cp <source> <destination>\n");
        return;
    }

    let mut split_idx = 0;
    while split_idx < trimmed.len() && trimmed[split_idx] != b' ' {
        split_idx += 1;
    }

    if split_idx >= trimmed.len() {
        puts(b"Usage: cp <source> <destination>\n");
        return;
    }

    let src = &trimmed[..split_idx];
    let dst = trim_slice(&trimmed[split_idx..]);

    if dst.is_empty() {
        puts(b"Usage: cp <source> <destination>\n");
        return;
    }

    let mut src_buf = [0u8; 64];
    let src_len = if src.len() < 63 { src.len() } else { 63 };
    let mut i = 0;
    while i < src_len {
        src_buf[i] = src[i];
        i += 1;
    }
    src_buf[src_len] = 0;

    let mut dst_buf = [0u8; 64];
    let dst_len = if dst.len() < 63 { dst.len() } else { 63 };
    i = 0;
    while i < dst_len {
        dst_buf[i] = dst[i];
        i += 1;
    }
    dst_buf[dst_len] = 0;

    // The kernel copies through a spool: a file of any size, whole.
    unsafe {
        let mut probe = core::mem::MaybeUninit::<VfsFile>::uninit();
        if vfs_find_file(src_buf.as_ptr(), probe.as_mut_ptr()) != 0 {
            fail();
            puts(b"cp: cannot open source file: ");
            puts(src);
            puts(b"\n");
            return;
        }
        let copied = syscall_copy_file(src_buf.as_ptr(), dst_buf.as_ptr());
        if copied >= 0 {
            puts(b"Copied ");
            puts(src);
            puts(b" -> ");
            puts(dst);
            puts(b" (");
            print_u32(copied as u32);
            puts(b" bytes)\n");
        } else {
            fail();
            puts(b"cp: failed to write destination file: ");
            puts(dst);
            puts(b"\n");
        }
    }
}

// Built-in Command: wc (Count lines, words, and bytes)
// Built-in Command: wc [-l] [-w] [-c] [FILE...] (the pipeline's input without FILE)
fn cmd_wc(args: &[u8]) {
    let words = split_words(args);
    let (mut show_l, mut show_w, mut show_c) = (false, false, false);
    let mut i = 0;
    while i < words.len() {
        let w = &words[i];
        if w == b"--" { i += 1; break; }
        if w.len() < 2 || w[0] != b'-' { break; }
        for &c in &w[1..] {
            match c {
                b'l' => show_l = true,
                b'w' => show_w = true,
                b'c' | b'm' => show_c = true,
                _ => { filter_error(&[b"usage: wc [-l] [-w] [-c] [FILE...]"]); fail(); return; }
            }
        }
        i += 1;
    }
    if !(show_l || show_w || show_c) { show_l = true; show_w = true; show_c = true; }
    let files: Vec<Vec<u8>> = if i < words.len() { words[i..].to_vec() } else { alloc::vec![b"-".to_vec()] };
    let report = |c: [u32; 3], name: &[u8]| {
        let mut first = true;
        for (on, v) in [(show_l, c[0]), (show_w, c[1]), (show_c, c[2])] {
            if on { if !first { puts(b" "); } print_u32(v); first = false; }
        }
        if !name.is_empty() { puts(b" "); puts(name); }
        puts(b"\n");
    };
    let mut total = [0u32; 3];
    for f in &files {
        let mut c = [0u32; 3];
        let mut in_word = false;
        let mut chunk = [0u8; 4096];
        let ok = match Input::open(f) {
            None => false,
            Some(mut input) => loop {
                match input.read(&mut chunk) {
                    None => break false,
                    Some(0) => break true,
                    Some(n) => {
                        c[2] = c[2].wrapping_add(n as u32);
                        for &b in &chunk[..n] {
                            if b == b'\n' { c[0] += 1; }
                            if matches!(b, b' ' | b'\t' | b'\n' | b'\r' | 0x0B | 0x0C) { in_word = false; }
                            else if !in_word { in_word = true; c[1] += 1; }
                        }
                    }
                }
            },
        };
        if !ok {
            filter_error(&[b"wc: cannot read ", if f == b"-" { b"input" } else { &f[..] }]);
            fail();
            continue;
        }
        for k in 0..3 { total[k] = total[k].wrapping_add(c[k]); }
        report(c, if f == b"-" { b"" } else { &f[..] });
    }
    if files.len() > 1 { report(total, b"total"); }
}

// Built-in Command: hexdump (Canonical hex dump)
fn cmd_hexdump(args: &[u8]) {
    let filename = trim_slice(args);
    if filename.is_empty() {
        puts(b"Usage: hexdump <filename>\n");
        return;
    }

    let mut fname_buf = [0u8; 64];
    let len = if filename.len() < 63 { filename.len() } else { 63 };
    let mut i = 0;
    while i < len {
        fname_buf[i] = filename[i];
        i += 1;
    }
    fname_buf[len] = 0;

    unsafe {
        let bytes_read = vfs_read_file_by_name(fname_buf.as_ptr(), SHELL_FILE_BUF!().as_mut_ptr(), 16384);
        if bytes_read < 0 {
            puts(b"hexdump: cannot open file: ");
            puts(filename);
            puts(b"\n");
            return;
        }

        let total = bytes_read as usize;
        let mut offset = 0;

        while offset < total {
            print_hex_u32(offset as u32);
            puts(b": ");

            let mut j = 0;
            while j < 16 {
                if offset + j < total {
                    let b = SHELL_FILE_BUF!()[offset + j];
                    print_hex_byte(b);
                    print_char(b' ');
                } else {
                    puts(b"   ");
                }
                if j == 7 {
                    print_char(b' ');
                }
                j += 1;
            }

            puts(b" |");
            j = 0;
            while j < 16 {
                if offset + j < total {
                    let b = SHELL_FILE_BUF!()[offset + j];
                    if b >= 32 && b <= 126 {
                        print_char(b);
                    } else {
                        print_char(b'.');
                    }
                }
                j += 1;
            }
            puts(b"|\n");

            offset += 16;
        }
    }
}

// Built-in Command: mkdir (Create directory)
fn cmd_mkdir(args: &[u8]) {
    let dirname = trim_slice(args);
    if dirname.is_empty() {
        puts(b"Usage: mkdir <directory>\n");
        return;
    }

    let mut dname_buf = [0u8; 64];
    let len = if dirname.len() < 63 { dirname.len() } else { 63 };
    let mut i = 0;
    while i < len {
        dname_buf[i] = dirname[i];
        i += 1;
    }
    dname_buf[len] = 0;

    let res = unsafe { vfs_mkdir(dname_buf.as_ptr()) };
    if res != 0 { fail(); }
    if res == 0 {
        puts(b"Created directory: ");
        puts(dirname);
        puts(b"\n");
    } else if res == -3 {
        puts(b"mkdir: directory already exists: ");
        puts(dirname);
        puts(b"\n");
    } else if res == -4 {
        puts(b"mkdir: disk full\n");
    } else {
        puts(b"mkdir: failed to create directory.\n");
    }
}

// Built-in Command: rmdir (Remove empty directory)
fn cmd_rmdir(args: &[u8]) {
    let dirname = trim_slice(args);
    if dirname.is_empty() {
        puts(b"Usage: rmdir <directory>\n");
        return;
    }

    let mut dname_buf = [0u8; 64];
    let len = if dirname.len() < 63 { dirname.len() } else { 63 };
    let mut i = 0;
    while i < len {
        dname_buf[i] = dirname[i];
        i += 1;
    }
    dname_buf[len] = 0;

    let res = unsafe { vfs_rmdir(dname_buf.as_ptr()) };
    if res != 0 { fail(); }
    if res == 0 {
        puts(b"Removed directory: ");
        puts(dirname);
        puts(b"\n");
    } else if res == -3 {
        puts(b"rmdir: directory not found: ");
        puts(dirname);
        puts(b"\n");
    } else if res == -4 {
        puts(b"rmdir: not a directory: ");
        puts(dirname);
        puts(b"\n");
    } else if res == -5 {
        puts(b"rmdir: cannot delete root directory\n");
    } else if res == -6 {
        puts(b"rmdir: directory not empty: ");
        puts(dirname);
        puts(b"\n");
    } else {
        puts(b"rmdir: failed to remove directory.\n");
    }
}

// Built-in Command: cd (Change current working directory)
fn cmd_cd(args: &[u8]) {
    let path = trim_slice(args);
    let mut path_buf = [0u8; 64];

    if path == b"~" {
        let uid = unsafe { permissions_uid() };
        let mut name = [0u8; 24];
        if username_for_uid(uid, &mut name) {
            let name_len = name.iter().position(|&b| b == 0).unwrap_or(24);
            if name_len + 6 < 63 {
                path_buf[..6].copy_from_slice(b"/HOME/");
                for i in 0..name_len {
                    let c = name[i];
                    path_buf[6 + i] = if c >= b'a' && c <= b'z' { c - 32 } else { c };
                }
                path_buf[6 + name_len] = 0;
                let mut probe = core::mem::MaybeUninit::<VfsFile>::uninit();
                if unsafe { vfs_find_file(path_buf.as_ptr(), probe.as_mut_ptr()) } == 0 {
                    if unsafe { vfs_chdir(path_buf.as_ptr()) } == 0 {
                        return;
                    }
                }
            }
        }
        let root = [b'/', 0];
        let _ = unsafe { vfs_chdir(root.as_ptr()) };
        return;
    }

    let len = if path.len() < 63 { path.len() } else { 63 };
    let mut i = 0;
    while i < len {
        path_buf[i] = path[i];
        i += 1;
    }
    path_buf[len] = 0;

    let res = unsafe {
        if len == 0 {
            let root = [b'/', 0];
            vfs_chdir(root.as_ptr())
        } else {
            vfs_chdir(path_buf.as_ptr())
        }
    };

    if res != 0 {
        fail();
        puts(b"cd: directory not found: ");
        puts(path);
        puts(b"\n");
    }
}

// Built-in Command: pwd (Print current working directory)
fn cmd_pwd(_args: &[u8]) {
    let mut buf = [0u8; 128];
    let len = unsafe { vfs_getcwd(buf.as_mut_ptr(), 128) };
    if len >= 0 {
        let ulen = len as usize;
        for i in 0..ulen {
            unsafe { print_char(buf[i]); }
        }
        puts(b"\n");
    } else {
        puts(b"pwd: error getting current directory\n");
    }
}

// =========================================================================
// Built-in Command: ls (Linux-style compact directory listing)
// =========================================================================

static mut LS_COL_OFFSET: usize = 0;

extern "C" fn ls_entry_callback(name_ptr: *const u8, _size: u32, is_dir: u8) {
    if name_ptr.is_null() {
        return;
    }

    unsafe {
        let mut name_len = 0;
        while *name_ptr.add(name_len) != 0 && name_len < 13 {
            name_len += 1;
        }

        // Each entry occupies its display width (name + 1 for trailing '/' if dir) + 2 spaces padding
        let entry_width = name_len + (if is_dir != 0 { 1 } else { 0 });
        let total_needed = entry_width + 2;

        // If printing this entry would exceed screen width (80 columns), wrap to new line
        if LS_COL_OFFSET > 0 && LS_COL_OFFSET + total_needed > 80 {
            print_char(b'\n');
            LS_COL_OFFSET = 0;
        }

        if is_dir != 0 {
            // Print directory name in green with trailing /
            let mut i = 0;
            while i < name_len {
                let pair = [*name_ptr.add(i), 0];
                print_color_string(pair.as_ptr(), 0x0A);
                i += 1;
            }
            let slash = [b'/', 0];
            print_color_string(slash.as_ptr(), 0x0A);
        } else {
            let mut i = 0;
            while i < name_len {
                print_char(*name_ptr.add(i));
                i += 1;
            }
        }

        // Add 2 spaces between columns
        print_char(b' ');
        print_char(b' ');
        LS_COL_OFFSET += total_needed;
    }
}

fn cmd_ls(args: &[u8]) {
    let target = trim_slice(args);
    let mut path_buf = [0u8; 128];
    if target.len() >= path_buf.len() {
        puts(b"ls: path too long\n");
        return;
    }
    path_buf[..target.len()].copy_from_slice(target);
    let path = if target.is_empty() { core::ptr::null() } else { path_buf.as_ptr() };
    unsafe {
        LS_COL_OFFSET = 0;
        if vfs_list_directory(path, ls_entry_callback) < 0 {
            fail();
            puts(b"ls: cannot read directory\n");
        } else if LS_COL_OFFSET > 0 {
            print_char(b'\n');
        }
    }
}

// =========================================================================
// Built-in Command: less (Full-screen file pager)
// =========================================================================

// Cell write for the pager's screen (goes through the kernel console so its
// copy of the screen stays in sync)
#[inline(always)]
fn vga_write(col: usize, row: usize, ch: u8, attr: u8) {
    if col < 80 && row < 25 {
        unsafe { console_put_cell(col as i32, row as i32, ch, attr); }
    }
}

// Pre-parsed line start offsets for the pager (supports files up to ~1024 lines)
static mut LESS_LINE_COUNT: usize = 0;

fn cmd_less(args: &[u8]) {
    let target = trim_slice(args);
    let mut display_name = target;
    let mut bytes_read;
    if target.is_empty() {
        bytes_read = unsafe { syscall_pipe_read(SHELL_FILE_BUF!().as_mut_ptr(), 32768) };
        if bytes_read < 0 {
            puts(b"Usage: less <filename|command> (or pipe input)\n");
            return;
        }
        display_name = b"pipe input";
    } else {
        bytes_read = -1;
        if target.len() < 64 {
            let mut fname_buf = [0u8; 64];
            for i in 0..target.len() {
                fname_buf[i] = target[i];
            }
            fname_buf[target.len()] = 0;
            bytes_read = unsafe {
                vfs_read_file_by_name(fname_buf.as_ptr(), SHELL_FILE_BUF!().as_mut_ptr(), 32768)
            };
        }
    }

    // (less COMMAND... is handled by the shell, which pipes the output in.)
    if !target.is_empty() && bytes_read < 0 {
        fail();
        puts(b"less: cannot open file: ");
        puts(target);
        puts(b"\n");
        return;
    }

    let total = bytes_read as usize;
    if total == 0 {
        puts(b"(empty file)\n");
        return;
    }

    // Pre-scan line start offsets
    unsafe {
        LESS_LINE_STARTS!()[0] = 0;
        LESS_LINE_COUNT = 1;

        let mut idx = 0;
        while idx < total {
            if SHELL_FILE_BUF!()[idx] == b'\n' && idx + 1 < total && LESS_LINE_COUNT < 1024 {
                LESS_LINE_STARTS!()[LESS_LINE_COUNT] = (idx + 1) as u32;
                LESS_LINE_COUNT += 1;
            }
            idx += 1;
        }
    }

    let page_lines: usize = 24; // 24 rows for content, row 24 for status bar
    let mut scroll: usize = 0;

    loop {
        // --- Render page ---
        unsafe { clear_screen(); }

        unsafe {
            let mut row: usize = 0;
            while row < page_lines {
                let line_idx = scroll + row;
                if line_idx >= LESS_LINE_COUNT {
                    // Past end of file: show ~ markers
                    let tilde = [b'~', 0];
                    print_color_string(tilde.as_ptr(), 0x09); // Light Blue
                    print_char(b'\n');
                } else {
                    let start = LESS_LINE_STARTS!()[line_idx] as usize;
                    let end = if line_idx + 1 < LESS_LINE_COUNT {
                        LESS_LINE_STARTS!()[line_idx + 1] as usize
                    } else {
                        total
                    };

                    let mut col: usize = 0;
                    let mut bi = start;
                    while bi < end {
                        let b = SHELL_FILE_BUF!()[bi];
                        if b == b'\r' {
                            bi += 1;
                            continue;
                        }
                        if b == b'\n' {
                            break;
                        }
                        if b == b'\t' {
                            // Expand tab to spaces (next multiple of 8)
                            let next_tab = (col + 8) & !7;
                            while col < next_tab && col < 80 {
                                print_char(b' ');
                                col += 1;
                            }
                        } else if col < 80 {
                            print_char(b);
                            col += 1;
                        }
                        bi += 1;
                    }
                    print_char(b'\n');
                }
                row += 1;
            }
        }

        // --- Render status bar on row 24 (black on grey, attribute 0x70) ---
        let status_attr: u8 = 0x70;

        // Clear entire status row
        for col in 0..80 {
            vga_write(col, 24, b' ', status_attr);
        }

        // Write filename
        let mut pos: usize = 1;
        let mut fi: usize = 0;
        while fi < display_name.len() && pos < 40 {
            vga_write(pos, 24, display_name[fi], status_attr);
            pos += 1;
            fi += 1;
        }

        // Write percentage or END indicator
        pos += 1;
        let at_end = unsafe { scroll + page_lines >= LESS_LINE_COUNT };
        let at_start = scroll == 0;

        let indicator: &[u8] = if at_start && at_end {
            b"(ALL)"
        } else if at_end {
            b"(END)"
        } else if at_start {
            b"(TOP)"
        } else {
            // Show approximate percentage
            let pct = unsafe {
                if LESS_LINE_COUNT > 0 {
                    ((scroll + page_lines) * 100) / LESS_LINE_COUNT
                } else {
                    100
                }
            };
            // We'll format this inline below
            b""
        };

        if !indicator.is_empty() {
            let mut ii = 0;
            while ii < indicator.len() && pos < 60 {
                vga_write(pos, 24, indicator[ii], status_attr);
                pos += 1;
                ii += 1;
            }
        } else {
            // Render numeric percentage
            let pct = unsafe {
                if LESS_LINE_COUNT > 0 {
                    ((scroll + page_lines) * 100) / LESS_LINE_COUNT
                } else {
                    100
                }
            };
            // Format pct as up to 3 digits
            let d2 = (pct / 100) as u8;
            let d1 = ((pct / 10) % 10) as u8;
            let d0 = (pct % 10) as u8;
            if d2 > 0 {
                vga_write(pos, 24, b'0' + d2, status_attr);
                pos += 1;
            }
            if d2 > 0 || d1 > 0 {
                vga_write(pos, 24, b'0' + d1, status_attr);
                pos += 1;
            }
            vga_write(pos, 24, b'0' + d0, status_attr);
            pos += 1;
            vga_write(pos, 24, b'%', status_attr);
        }

        // Help hint on right side
        let hint = b"q:Quit j/k:Scroll Space:Page";
        let hint_start = 80 - hint.len() - 1;
        let mut hi = 0;
        while hi < hint.len() {
            vga_write(hint_start + hi, 24, hint[hi], status_attr);
            hi += 1;
        }

        // Position cursor at end of status bar (hide it)
        unsafe { set_cursor_pos(79, 24); }

        // --- Handle input ---
        let key = unsafe { get_char() };

        if key == b'q' || key == b'Q' {
            break;
        }

        let max_scroll = unsafe {
            if LESS_LINE_COUNT > page_lines {
                LESS_LINE_COUNT - page_lines
            } else {
                0
            }
        };

        if key == b'j' || key == KEY_DOWN || key == b'\n' || key == b'\r' {
            if scroll < max_scroll {
                scroll += 1;
            }
        } else if key == b'k' || key == KEY_UP {
            if scroll > 0 {
                scroll -= 1;
            }
        } else if key == b' ' || key == KEY_PAGEDOWN || key == b'f' {
            scroll += page_lines;
            if scroll > max_scroll {
                scroll = max_scroll;
            }
        } else if key == b'b' || key == KEY_PAGEUP {
            if scroll >= page_lines {
                scroll -= page_lines;
            } else {
                scroll = 0;
            }
        } else if key == b'g' || key == KEY_HOME {
            scroll = 0;
        } else if key == b'G' || key == KEY_END {
            scroll = max_scroll;
        } else if key == b'd' {
            // Half-page down
            scroll += page_lines / 2;
            if scroll > max_scroll {
                scroll = max_scroll;
            }
        } else if key == b'u' {
            // Half-page up
            if scroll >= page_lines / 2 {
                scroll -= page_lines / 2;
            } else {
                scroll = 0;
            }
        }
    }

    unsafe { clear_screen(); }
}

// =========================================================================
// Built-in Command: cat (Concatenate and print files / standard input)
// =========================================================================

fn cmd_cat(args: &[u8]) {
    let words = split_words(args);
    let files: Vec<Vec<u8>> = if words.is_empty() { alloc::vec![b"-".to_vec()] } else { words };
    for f in &files {
        let Some(mut input) = Input::open(f) else {
            fail();
            puts(b"cat: ");
            puts(f);
            puts(b": No such file or directory\n");
            continue;
        };
        // A chunk at a time: files and pipes of any size.
        let buf = unsafe { &mut SHELL_FILE_BUF!()[..] };
        loop {
            match input.read(buf) {
                // no pipeline input: echo the keyboard until Ctrl+C or Ctrl+D
                None if f == b"-" => { cat_keyboard(); break; }
                None => { fail(); break; }
                Some(0) => break,
                Some(n) => if !write_out(&buf[..n]) { return; },
            }
        }
    }
}

fn cat_keyboard() {
    loop {
        let c = unsafe { get_char() };
        if c == 0x03 || c == 0x04 {
            if c == 0x03 { puts(b"^C\n"); }
            break;
        }
        unsafe { print_char(c); }
    }
}

/// echo [-n] words...: prints the words separated by single spaces, with
/// quotes removed and backslash escapes applied as a POSIX shell would.
fn cmd_echo(args: &[u8]) {
    let mut i = 0usize;
    let mut newline = true;
    let a = trim_slice(args);
    if a.len() >= 2 && a[0] == b'-' && a[1] == b'n' && (a.len() == 2 || a[2] == b' ' || a[2] == b'\t') {
        newline = false;
        i = 2;
    }
    let mut first = true;
    while i < a.len() {
        while i < a.len() && (a[i] == b' ' || a[i] == b'\t') { i += 1; }
        if i >= a.len() { break; }
        if !first { print_char(b' '); }
        first = false;
        let mut quote = 0u8;
        while i < a.len() && (quote != 0 || (a[i] != b' ' && a[i] != b'\t')) {
            let c = a[i];
            i += 1;
            if quote != 0 {
                if c == quote { quote = 0; continue; }
                if quote == b'"' && c == b'\\' && i < a.len() && (a[i] == b'"' || a[i] == b'\\' || a[i] == b'$') {
                    print_char(a[i]);
                    i += 1;
                    continue;
                }
                print_char(c);
            } else if c == b'\'' || c == b'"' {
                quote = c;
            } else if c == b'\\' && i < a.len() {
                print_char(a[i]);
                i += 1;
            } else {
                print_char(c);
            }
        }
    }
    if newline { print_char(b'\n'); }
}

fn split_word(input: &[u8]) -> (&[u8], &[u8]) {
    let mut end = 0;
    while end < input.len() && input[end] != b' ' && input[end] != b'\t' { end += 1; }
    (&input[..end], trim_slice(&input[end..]))
}

fn parse_number(input: &[u8], radix: u32) -> Option<u32> {
    if input.is_empty() { return None; }
    let mut value = 0u32;
    for &byte in input {
        let digit = match byte {
            b'0'..=b'9' => (byte - b'0') as u32,
            b'a'..=b'f' => (byte - b'a' + 10) as u32,
            b'A'..=b'F' => (byte - b'A' + 10) as u32,
            _ => return None,
        };
        if digit >= radix || value > (u32::MAX - digit) / radix { return None; }
        value = value * radix + digit;
    }
    Some(value)
}

fn print_octal_mode(mode: u32) {
    for shift in [9, 6, 3, 0] {
        print_char(b'0' + ((mode >> shift) & 7) as u8);
    }
}

fn cmd_id(_args: &[u8]) {
    unsafe {
        let uid = permissions_uid();
        let gid = permissions_gid();
        puts(b"uid="); print_u32(uid);
        let mut name = [0u8; 24];
        if username_for_uid(uid, &mut name) {
            puts(b"(");
            puts(&name[..name.iter().position(|&b| b == 0).unwrap_or(24)]);
            puts(b")");
        }
        puts(b" gid="); print_u32(gid);
        print_char(b'\n');
    }
}

fn cmd_whoami(_args: &[u8]) {
    let uid = unsafe { permissions_uid() };
    let mut name = [0u8; 24];
    if username_for_uid(uid, &mut name) {
        puts(&name[..name.iter().position(|&b| b == 0).unwrap_or(24)]);
        print_char(b'\n');
    } else if uid == 0 {
        puts(b"root\n");
    } else {
        puts(b"uid-"); print_u32(uid); print_char(b'\n');
    }
}

fn cmd_chmod(args: &[u8]) {
    let (mode_text, rest) = split_word(trim_slice(args));
    let (path, extra) = split_word(rest);
    let mode = parse_number(mode_text, 8);
    if mode.is_none() || path.is_empty() || !extra.is_empty() || mode.unwrap() > 0o7777 {
        puts(b"Usage: chmod <octal-mode> <path> (for example chmod 0644 file.txt)\n");
        return;
    }
    let mut path_buf = [0u8; 128];
    if path.len() >= path_buf.len() { puts(b"chmod: path is too long\n"); return; }
    path_buf[..path.len()].copy_from_slice(path);
    unsafe {
        if permissions_chmod(path_buf.as_ptr(), mode.unwrap()) == 0 {
            puts(b"Mode set to "); print_octal_mode(mode.unwrap()); print_char(b'\n');
        } else { puts(b"chmod: permission denied or path not found\n"); }
    }
}

fn cmd_chown(args: &[u8]) {
    let (owner_text, rest) = split_word(trim_slice(args));
    let (path, extra) = split_word(rest);
    if owner_text.is_empty() || path.is_empty() || !extra.is_empty() {
        puts(b"Usage: chown <uid[:gid]> <path>\n");
        return;
    }
    let colon = owner_text.iter().position(|&b| b == b':');
    let uid_text = colon.map_or(owner_text, |i| &owner_text[..i]);
    let gid_text = colon.map(|i| &owner_text[i + 1..]);
    let uid = match parse_number(uid_text, 10) { Some(v) => v, None => { puts(b"chown: invalid uid/gid\n"); return; } };
    let mut path_buf = [0u8; 128];
    if path.len() >= path_buf.len() { puts(b"chown: path is too long\n"); return; }
    path_buf[..path.len()].copy_from_slice(path);
    unsafe {
        let mut mode = 0u32;
        let mut old_uid = 0u32;
        let mut old_gid = 0u32;
        if permissions_get(path_buf.as_ptr(), &mut mode, &mut old_uid, &mut old_gid) != 0 {
            puts(b"chown: path not found\n"); return;
        }
        let gid = match gid_text {
            Some(text) => match parse_number(text, 10) {
                Some(v) => v,
                None => { puts(b"chown: invalid uid/gid\n"); return; }
            },
            None => old_gid,
        };
        if permissions_chown(path_buf.as_ptr(), uid, gid) == 0 {
            puts(b"Ownership updated\n");
        } else { puts(b"chown: root privileges required\n"); }
    }
}

fn cmd_umask(args: &[u8]) {
    let text = trim_slice(args);
    if text.is_empty() {
        let mask = unsafe { permissions_umask() };
        print_octal_mode(mask);
        print_char(b'\n');
        return;
    }
    let (word, rest) = split_word(text);
    let parsed = parse_number(word, 8);
    if parsed.is_none() || parsed.unwrap() > 0o777 || !rest.is_empty() {
        puts(b"Usage: umask [octal-mask]\n");
        return;
    }
    let previous = unsafe { permissions_set_umask(parsed.unwrap()) };
    puts(b"umask "); print_octal_mode(previous); puts(b" -> ");
    print_octal_mode(parsed.unwrap()); print_char(b'\n');
}

fn cmd_stat(args: &[u8]) {
    let path = trim_slice(args);
    if path.is_empty() || path.iter().any(|&b| b == b' ' || b == b'\t') {
        puts(b"Usage: stat <path>\n"); return;
    }
    let mut path_buf = [0u8; 128];
    if path.len() >= path_buf.len() { puts(b"stat: path is too long\n"); return; }
    path_buf[..path.len()].copy_from_slice(path);
    unsafe {
        let mut mode = 0u32; let mut uid = 0u32; let mut gid = 0u32;
        if permissions_check(path_buf.as_ptr(), 0) != 0 ||
            permissions_get(path_buf.as_ptr(), &mut mode, &mut uid, &mut gid) != 0 {
            fail(); puts(b"stat: path not found or inaccessible\n"); return;
        }
        let mut file = core::mem::MaybeUninit::<VfsFile>::uninit();
        if vfs_find_file(path_buf.as_ptr(), file.as_mut_ptr()) != 0 {
            puts(b"stat: path not found\n"); return;
        }
        let file = file.assume_init();
        if mode & 0o170000 == 0o040000 { puts(b"directory "); }
        else { puts(b"file "); }
        puts(path); puts(b" mode="); print_octal_mode(mode & 0o7777);
        puts(b" uid="); print_u32(uid); puts(b" gid="); print_u32(gid);
        puts(b" size="); print_u32(file.size); puts(b" bytes\n");
    }
}

#[repr(C)]
struct VfsFile {
    name: [u8; 13],
    size: u32,
    first_cluster: u32,
    attributes: u8,
    volume_index: u8,
    driver: *const u8,
}

fn cmd_access(args: &[u8]) {
    let (mode_text, path) = split_word(trim_slice(args));
    if mode_text.is_empty() || path.is_empty() || path.iter().any(|&b| b == b' ' || b == b'\t') {
        puts(b"Usage: access <rwx> <path>\n"); return;
    }
    let mut requested = 0u32;
    for &byte in mode_text {
        match byte {
            b'r' => requested |= 4,
            b'w' => requested |= 2,
            b'x' => requested |= 1,
            _ => { puts(b"access: use only r, w, and x\n"); return; }
        }
    }
    let mut path_buf = [0u8; 128];
    if path.len() >= path_buf.len() { puts(b"access: path is too long\n"); return; }
    path_buf[..path.len()].copy_from_slice(path);
    if unsafe { permissions_check(path_buf.as_ptr(), requested) } == 0 {
        puts(b"allowed\n");
    } else { fail(); puts(b"denied\n"); }
}

fn cmd_runas(args: &[u8]) {
    let (uid_text, rest) = split_word(trim_slice(args));
    let (gid_text, command_and_args) = split_word(rest);
    let (command, app_args) = split_word(command_and_args);
    if uid_text.is_empty() || gid_text.is_empty() || command.is_empty() ||
        unsafe { permissions_uid() } != 0 {
        puts(b"Usage: runas <uid> <gid> <app> [arguments] (root only)\n"); return;
    }
    let uid = match parse_number(uid_text, 10) { Some(v) => v, None => { puts(b"runas: invalid uid/gid\n"); return; } };
    let gid = match parse_number(gid_text, 10) { Some(v) => v, None => { puts(b"runas: invalid uid/gid\n"); return; } };
    if command.len() >= 128 || app_args.len() >= LINE_MAX { puts(b"runas: command line is too long\n"); return; }
    unsafe {
        let old_uid = permissions_uid();
        let old_gid = permissions_gid();
        let old_umask = permissions_umask();
        if permissions_set_gid(gid) != 0 || permissions_set_uid(uid) != 0 {
            permissions_set_identity(old_uid, old_gid);
            puts(b"runas: unable to set identity\n"); return;
        }
        let mut command_buf = [0u8; 128];
        let mut args_buf = [0u8; LINE_MAX];
        command_buf[..command.len()].copy_from_slice(command);
        args_buf[..app_args.len()].copy_from_slice(app_args);
        set_program_environment(&[]);
        let _ = exec_user_command(command_buf.as_ptr(), args_buf.as_ptr());
        permissions_set_identity(old_uid, old_gid);
        let _ = permissions_set_umask(old_umask);
    }
}

fn read_secret(prompt: &[u8]) -> ([u8; 65], usize) {
    puts(prompt);
    let mut secret = [0u8; 65];
    let mut len = 0usize;
    loop {
        let key = unsafe { get_char() };
        if key == b'\r' || key == b'\n' { print_char(b'\n'); break; }
        if key == 8 || key == 127 {
            if len > 0 { len -= 1; secret[len] = 0; }
            continue;
        }
        if key >= 0x20 && key < 0x7f && len < 64 { secret[len] = key; len += 1; }
    }
    (secret, len)
}

fn username_for_uid(uid: u32, out: &mut [u8; 24]) -> bool {
    let mut i = 0;
    while i < unsafe { accounts_count() } {
        let mut account_uid = 0; let mut gid = 0; let mut flags = 0;
        if unsafe { accounts_get(i, out.as_mut_ptr(), &mut account_uid, &mut gid, &mut flags) } == 0 && account_uid == uid { return true; }
        i += 1;
    }
    false
}

fn cmd_users(_args: &[u8]) {
    let mut i = 0;
    while i < unsafe { accounts_count() } {
        let mut name = [0u8; 24]; let mut uid = 0; let mut gid = 0; let mut flags = 0;
        if unsafe { accounts_get(i, name.as_mut_ptr(), &mut uid, &mut gid, &mut flags) } == 0 {
            puts(&name[..name.iter().position(|&b| b == 0).unwrap_or(name.len())]);
            puts(b" uid="); print_u32(uid); puts(b" gid="); print_u32(gid);
            if flags & 1 != 0 { puts(b" sudo"); }
            print_char(b'\n');
        }
        i += 1;
    }
}

fn cmd_useradd(args: &[u8]) {
    let (name, rest) = split_word(trim_slice(args));
    let (uid_text, rest) = split_word(rest);
    let (gid_text, flags_text) = split_word(rest);
    if unsafe { permissions_uid() } != 0 || name.is_empty() || name.len() >= 24 || uid_text.is_empty() || gid_text.is_empty() ||
        (!flags_text.is_empty() && flags_text != b"sudo") {
        puts(b"Usage: useradd <name> <uid> <gid> [sudo] (root only)\n"); return;
    }
    let uid = match parse_number(uid_text,10) {Some(v)=>v,None=>{puts(b"useradd: invalid uid\n");return;}};
    let gid = match parse_number(gid_text,10) {Some(v)=>v,None=>{puts(b"useradd: invalid gid\n");return;}};
    let mut account_name=[0u8;24]; account_name[..name.len()].copy_from_slice(name);
    let flags=if flags_text==b"sudo" {1} else {0};
    if unsafe { accounts_create(account_name.as_ptr(),uid,gid,flags) } == 0 {
        puts(b"Account created; set its password with passwd ");puts(name);print_char(b'\n');
        // Create home directory /HOME/<NAME>
        let mut home = [0u8; 64];
        home[..6].copy_from_slice(b"/HOME/");
        for i in 0..name.len() {
            let c = name[i];
            home[6 + i] = if c >= b'a' && c <= b'z' { c - 32 } else { c };
        }
        home[6 + name.len()] = 0;
        unsafe {
            // Ensure /HOME exists first
            let home_root = b"/HOME\0";
            let _ = vfs_mkdir(home_root.as_ptr());
            if vfs_mkdir(home.as_ptr()) == 0 {
                let _ = permissions_chown(home.as_ptr(), uid, gid);
                let _ = permissions_chmod(home.as_ptr(), 0o0750);
                puts(b"Home directory created: ");
                puts(&home[..6 + name.len()]);
                print_char(b'\n');
            }
        }
    }
    else { puts(b"useradd: account or UID already exists, or database is unavailable\n"); }
}

fn cmd_userdel(args: &[u8]) {
    let name=trim_slice(args);
    if unsafe{permissions_uid()}!=0||name.is_empty()||name.len()>=24||name.iter().any(|&b|b==b' '||b==b'\t') {puts(b"Usage: userdel <name> (root only; root cannot be deleted)\n");return;}
    let mut account_name=[0u8;24];account_name[..name.len()].copy_from_slice(name);
    if unsafe{accounts_delete(account_name.as_ptr())}==0 {puts(b"Account deleted; files owned by its UID are unchanged\n");}
    else {puts(b"userdel: account not found, root account protected, or database unavailable\n");}
}

fn cmd_usermod(args: &[u8]) {
    let (name,setting)=split_word(trim_slice(args));
    if unsafe{permissions_uid()}!=0||name.is_empty()||name.len()>=24||(setting!=b"sudo"&&setting!=b"nosudo") {puts(b"Usage: usermod <name> sudo|nosudo (root only)\n");return;}
    let mut account_name=[0u8;24];account_name[..name.len()].copy_from_slice(name);
    let flags=if setting==b"sudo" {1} else {0};
    if unsafe{accounts_set_flags(account_name.as_ptr(),flags)}==0 {puts(b"Account privileges updated\n");}
    else {puts(b"usermod: account not found, root account protected, or database unavailable\n");}
}

fn cmd_passwd(args: &[u8]) {
    let target_arg=trim_slice(args);
    if target_arg.iter().any(|&b|b==b' '||b==b'\t') {puts(b"Usage: passwd [username]\n");return;}
    let current_uid=unsafe{permissions_uid()};
    let mut current=[0u8;24];
    if target_arg.is_empty() {
        if !username_for_uid(current_uid,&mut current){puts(b"passwd: current UID has no account\n");return;}
    } else {
        if current_uid!=0 {puts(b"passwd: root privileges required to set another user's password\n");return;}
        if target_arg.len()>=24 {puts(b"passwd: invalid username\n");return;}
        current[..target_arg.len()].copy_from_slice(target_arg);
    }
    let (first,first_len)=read_secret(b"New password: ");
    if first_len==0 {puts(b"passwd: empty passwords are not allowed\n");return;}
    let (second,second_len)=read_secret(b"Retype new password: ");
    if first_len!=second_len || first[..first_len]!=second[..second_len] {puts(b"passwd: passwords do not match\n");return;}
    let name=current.as_ptr();
    if unsafe{accounts_set_password(name,first.as_ptr())}==0 {puts(b"Password updated\n");} else {puts(b"passwd: unable to update password\n");}
}

fn cmd_su(args: &[u8]) {
    let target=trim_slice(args);
    if target.iter().any(|&b|b==b' '||b==b'\t') {puts(b"Usage: su [username]\n");return;}
    let mut target_name=[0u8;24];
    if target.is_empty() {target_name[..4].copy_from_slice(b"root");}
    else if target.len()<24 {target_name[..target.len()].copy_from_slice(target);}
    else {puts(b"su: invalid username\n");return;}
    let mut uid=0;let mut gid=0;let mut flags=0;
    if unsafe{accounts_lookup(target_name.as_ptr(),&mut uid,&mut gid,&mut flags)}!=0 {puts(b"su: unknown account\n");return;}
    if unsafe{permissions_uid()}!=0 {
        let (mut password,len)=read_secret(b"Password: ");
        password[len]=0;
        if unsafe{accounts_authenticate(target_name.as_ptr(),password.as_ptr())}!=0 {puts(b"su: authentication failed\n");return;}
    }
    unsafe{permissions_set_identity(uid,gid);}
    puts(b"Switched to ");puts(&target_name[..target_name.iter().position(|&b|b==0).unwrap_or(24)]);print_char(b'\n');
}

// sudo and run are carried out by the shell (CykHost::run), which can run
// any command of the language; these entries list them in help.
fn cmd_sudo(_args: &[u8]) {
    puts(b"Usage: sudo <command> [arguments]\n");
}

fn cmd_login(args: &[u8]) {
    let target = trim_slice(args);
    if target.iter().any(|&b| b == b' ' || b == b'\t') {
        puts(b"Usage: login [username]\n");
        return;
    }
    let mut target_name = [0u8; 24];
    if target.is_empty() {
        puts(b"Username: ");
        let mut len = 0usize;
        loop {
            let key = unsafe { get_char() };
            if key == b'\r' || key == b'\n' { print_char(b'\n'); break; }
            if key == 8 || key == 127 {
                if len > 0 { len -= 1; target_name[len] = 0; puts(b"\x08 \x08"); }
                continue;
            }
            if key >= 0x20 && key < 0x7f && len < 23 {
                target_name[len] = key; len += 1; print_char(key);
            }
        }
        if len == 0 { return; }
    } else if target.len() < 24 {
        target_name[..target.len()].copy_from_slice(target);
    } else {
        puts(b"login: invalid username\n");
        return;
    }
    let mut uid = 0;
    let mut gid = 0;
    let mut flags = 0;
    if unsafe { accounts_lookup(target_name.as_ptr(), &mut uid, &mut gid, &mut flags) } != 0 {
        puts(b"login: unknown account\n");
        return;
    }
    let (mut password, len) = read_secret(b"Password: ");
    password[len] = 0;
    if unsafe { accounts_authenticate(target_name.as_ptr(), password.as_ptr()) } != 0 {
        puts(b"login: authentication failed\n");
        return;
    }
    unsafe { permissions_set_identity(uid, gid); }
    puts(b"Logged in as ");
    puts(&target_name[..target_name.iter().position(|&b| b == 0).unwrap_or(24)]);
    print_char(b'\n');

    // cd to home directory if it exists
    let mut home = [0u8; 64];
    home[..6].copy_from_slice(b"/HOME/");
    let name_len = target_name.iter().position(|&b| b == 0).unwrap_or(24);
    if name_len + 6 < 63 {
        // Copy name as uppercase for FAT/ext2 compatibility
        for i in 0..name_len {
            let c = target_name[i];
            home[6 + i] = if c >= b'a' && c <= b'z' { c - 32 } else { c };
        }
        home[6 + name_len] = 0;
        unsafe {
            let mut probe = core::mem::MaybeUninit::<VfsFile>::uninit();
            if vfs_find_file(home.as_ptr(), probe.as_mut_ptr()) == 0 {
                vfs_chdir(home.as_ptr());
            }
        }
    }
}

fn cd_user_home(target_name: &[u8; 24]) {
    let mut home = [0u8; 64];
    home[..6].copy_from_slice(b"/HOME/");
    let name_len = target_name.iter().position(|&b| b == 0).unwrap_or(24);
    if name_len + 6 < 63 {
        for i in 0..name_len {
            let c = target_name[i];
            home[6 + i] = if c >= b'a' && c <= b'z' { c - 32 } else { c };
        }
        home[6 + name_len] = 0;
        unsafe {
            let mut probe = core::mem::MaybeUninit::<VfsFile>::uninit();
            if vfs_find_file(home.as_ptr(), probe.as_mut_ptr()) == 0 {
                vfs_chdir(home.as_ptr());
                return;
            }
        }
    }
    unsafe { vfs_chdir(b"/\0".as_ptr()); }
}

fn run_login_manager() {
    puts(b"========================================\n");
    puts_color(b" CykOS Login Manager\n", 0x0B);
    puts(b"========================================\n");

    loop {
        puts(b"cykos login: ");
        let mut target_name = [0u8; 24];
        let mut len = 0usize;
        loop {
            let key = unsafe { get_char() };
            if key == 0x03 {
                puts(b"^C\n");
                len = 0;
                break;
            }
            if key == b'\r' || key == b'\n' {
                print_char(b'\n');
                break;
            }
            if key == 8 || key == 127 {
                if len > 0 {
                    len -= 1;
                    target_name[len] = 0;
                    puts(b"\x08 \x08");
                }
                continue;
            }
            if key >= 0x20 && key < 0x7f && len < 23 {
                target_name[len] = key;
                len += 1;
                print_char(key);
            }
        }
        if len == 0 { continue; }

        let mut uid = 0;
        let mut gid = 0;
        let mut flags = 0;
        if unsafe { accounts_lookup(target_name.as_ptr(), &mut uid, &mut gid, &mut flags) } != 0 {
            let (_pw, _) = read_secret(b"Password: ");
            puts_color(b"Login incorrect\n\n", 0x0C);
            continue;
        }

        let has_pw = unsafe { accounts_has_password(target_name.as_ptr()) };
        if has_pw == 1 {
            let (mut password, pw_len) = read_secret(b"Password: ");
            password[pw_len] = 0;
            if unsafe { accounts_authenticate(target_name.as_ptr(), password.as_ptr()) } != 0 {
                puts_color(b"Login incorrect\n\n", 0x0C);
                continue;
            }
        } else {
            puts_color(b"No password configured for this account.\n", 0x0E);
            let (mut password, pw_len) = read_secret(b"Set password (Enter to skip): ");
            password[pw_len] = 0;
            if pw_len > 0 {
                unsafe {
                    permissions_set_identity(0, 0);
                    if accounts_set_password(target_name.as_ptr(), password.as_ptr()) == 0 {
                        puts_color(b"Password updated.\n", 0x0A);
                    }
                }
            }
        }

        unsafe { permissions_set_identity(uid, gid); }
        cd_user_home(&target_name);
        puts_color(b"Welcome, ", 0x0A);
        puts_color(&target_name[..len], 0x0A);
        puts(b"!\n\n");
        break;
    }
}

fn cmd_logout(_args: &[u8]) {
    unsafe {
        permissions_set_identity(0, 0);
        console_clear();
    }
    run_login_manager();
}

fn cmd_who(_args: &[u8]) {
    let uid = unsafe { permissions_uid() };
    let mut name = [0u8; 24];
    if username_for_uid(uid, &mut name) {
        puts(&name[..name.iter().position(|&b| b == 0).unwrap_or(24)]);
    } else {
        puts(b"uid-"); print_u32(uid);
    }
    puts(b"       console\n");
}

fn cmd_groups(_args: &[u8]) {
    let uid = unsafe { permissions_uid() };
    let gid = unsafe { permissions_gid() };
    let mut name = [0u8; 24];
    if username_for_uid(uid, &mut name) {
        puts(&name[..name.iter().position(|&b| b == 0).unwrap_or(24)]);
    } else {
        puts(b"uid-"); print_u32(uid);
    }
    puts(b" : gid-");
    print_u32(gid);
    if uid == 0 { puts(b" root wheel"); }
    print_char(b'\n');
}

fn cmd_ps(_args: &[u8]) {
    let mut tasks = [SchedTaskInfo { pid: 0, state: 0, name: [0u8; 24], total_ticks: 0 }; 16];
    let count = unsafe { sched_list_tasks(tasks.as_mut_ptr(), 16) };
    puts(b"PID   STATE     TICKS     NAME\n");
    for i in 0..(count.max(0) as usize) {
        let t = &tasks[i];
        print_u32(t.pid);
        puts(b"     ");
        let state_str: &[u8] = match t.state {
            1 => b"READY     ",
            2 => b"RUNNING   ",
            3 => b"BLOCKED   ",
            4 => b"ZOMBIE    ",
            _ => b"UNKNOWN   ",
        };
        puts(state_str);
        print_u32(t.total_ticks);
        puts(b"         ");
        let name_len = t.name.iter().position(|&b| b == 0).unwrap_or(24);
        puts(&t.name[..name_len]);
        print_char(b'\n');
    }
}

fn print_ipv4(ip: u32) {
    print_u32((ip >> 24) & 0xFF);
    unsafe { print_char(b'.'); }
    print_u32((ip >> 16) & 0xFF);
    unsafe { print_char(b'.'); }
    print_u32((ip >> 8) & 0xFF);
    unsafe { print_char(b'.'); }
    print_u32(ip & 0xFF);
}

fn parse_ipv4(s: &[u8]) -> Option<u32> {
    if s.is_empty() { return None; }
    let mut parts = [0u32; 4];
    let mut part_idx = 0usize;
    let mut cur = 0u32;
    let mut has_digit = false;
    for &b in s {
        if b == b'.' {
            if !has_digit || part_idx >= 3 || cur > 255 { return None; }
            parts[part_idx] = cur;
            part_idx += 1;
            cur = 0;
            has_digit = false;
        } else if b >= b'0' && b <= b'9' {
            cur = cur * 10 + (b - b'0') as u32;
            if cur > 255 { return None; }
            has_digit = true;
        } else {
            return None;
        }
    }
    if !has_digit || part_idx != 3 || cur > 255 { return None; }
    parts[3] = cur;
    Some((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3])
}

fn split_first_word(s: &[u8]) -> (&[u8], &[u8]) {
    let t = trim_slice(s);
    let pos = t.iter().position(|&b| b == b' ' || b == b'\t').unwrap_or(t.len());
    (&t[..pos], trim_slice(&t[pos..]))
}

fn cmd_ifconfig(args: &[u8]) {
    let trimmed = trim_slice(args);
    let mut info = NetInfo {
        available: 0, link_up: 0, mac: [0; 6],
        ip: 0, netmask: 0, gateway: 0, dns: 0,
        rx_packets: 0, tx_packets: 0, hw_name: [0; 32],
    };
    if unsafe { net_get_info(&mut info as *mut NetInfo) } != 0 || info.available == 0 {
        puts(b"ifconfig: no network interface available\n");
        return;
    }

    if !trimmed.is_empty() {
        let (ip_tok, rest1) = split_first_word(trimmed);
        let (mask_tok, rest2) = split_first_word(rest1);
        let (gw_tok, _) = split_first_word(rest2);

        let ip = match parse_ipv4(ip_tok) {
            Some(v) => v,
            None => {
                puts(b"Usage: ifconfig [<ip> [netmask] [gateway]]\n");
                return;
            }
        };
        let mask = if mask_tok.is_empty() {
            0xFFFFFF00u32
        } else {
            match parse_ipv4(mask_tok) {
                Some(v) => v,
                None => { puts(b"ifconfig: invalid netmask\n"); return; }
            }
        };
        let gw = if gw_tok.is_empty() {
            0u32
        } else {
            match parse_ipv4(gw_tok) {
                Some(v) => v,
                None => { puts(b"ifconfig: invalid gateway\n"); return; }
            }
        };
        if unsafe { net_set_config(ip, mask, gw) } == 0 {
            puts(b"Interface configured: ");
            print_ipv4(ip);
            puts(b"\n");
        } else {
            puts(b"ifconfig: failed to configure interface\n");
        }
        return;
    }

    let hw_len = info.hw_name.iter().position(|&b| b == 0).unwrap_or(32);
    puts(b"eth0: ");
    puts(&info.hw_name[..hw_len]);
    if info.link_up != 0 {
        puts(b" [LINK UP]\n");
    } else {
        puts(b" [LINK DOWN]\n");
    }
    puts(b"  MAC:     ");
    for i in 0..6 {
        print_hex_byte(info.mac[i]);
        if i < 5 { unsafe { print_char(b':'); } }
    }
    puts(b"\n  IPv4:    ");
    print_ipv4(info.ip);
    puts(b"\n  Netmask: ");
    print_ipv4(info.netmask);
    puts(b"\n  Gateway: ");
    print_ipv4(info.gateway);
    puts(b"\n  DNS:     ");
    print_ipv4(info.dns);
    puts(b"\n  RX pkts: ");
    print_u32(info.rx_packets);
    puts(b"  TX pkts: ");
    print_u32(info.tx_packets);
    unsafe { print_char(b'\n'); }
}

fn cmd_dhcp(_args: &[u8]) {
    puts(b"Sending DHCP discovery...\n");
    if unsafe { net_dhcp() } == 0 {
        let mut info = NetInfo {
            available: 0, link_up: 0, mac: [0; 6],
            ip: 0, netmask: 0, gateway: 0, dns: 0,
            rx_packets: 0, tx_packets: 0, hw_name: [0; 32],
        };
        unsafe { net_get_info(&mut info as *mut NetInfo); }
        puts(b"DHCP lease acquired: ");
        print_ipv4(info.ip);
        puts(b" (gw ");
        print_ipv4(info.gateway);
        puts(b")\n");
    } else {
        puts(b"dhcp: failed or timed out\n");
    }
}

/// Extracts the host from a URL-like argument: drops "scheme://", "user@",
/// the path/query/fragment, a ":port" suffix and surrounding brackets.
fn host_from_target(target: &[u8]) -> &[u8] {
    let mut t = target;
    if let Some(p) = t.windows(3).position(|w| w == b"://") {
        t = &t[p + 3..];
    }
    let end = t.iter().position(|&b| b == b'/' || b == b'?' || b == b'#').unwrap_or(t.len());
    t = &t[..end];
    if let Some(at) = t.iter().rposition(|&b| b == b'@') {
        t = &t[at + 1..];
    }
    if t.first() == Some(&b'[') {
        let close = t.iter().position(|&b| b == b']').unwrap_or(t.len());
        return &t[1..close];
    }
    if let Some(colon) = t.iter().position(|&b| b == b':') {
        t = &t[..colon];
    }
    t
}

fn net_error_text(err: i32) -> &'static [u8] {
    match -err {
        2 => b"unknown host",
        22 => b"invalid host name",
        100 => b"network is down (no interface or address; try 'dhcp')",
        101 => b"network is unreachable",
        110 => b"timed out",
        113 => b"no route to host",
        11 => b"name server failure",
        _ => b"error",
    }
}

/// Resolves a host name, dotted quad or URL to an IPv4 address.
fn resolve_target(target: &[u8], cmd: &[u8]) -> Option<(u32, [u8; 256], usize)> {
    let host = host_from_target(target);
    let mut name = [0u8; 256];
    if host.is_empty() || host.len() >= name.len() {
        puts(cmd);
        puts(b": invalid host\n");
        return None;
    }
    name[..host.len()].copy_from_slice(host);
    let mut ip = 0u32;
    let res = unsafe { net_resolve(name.as_ptr(), &mut ip as *mut u32) };
    if res != 0 {
        puts(cmd);
        puts(b": ");
        puts(host);
        puts(b": ");
        puts(net_error_text(res));
        puts(b"\n");
        return None;
    }
    Some((ip, name, host.len()))
}

fn parse_count(tok: &[u8]) -> Option<u32> {
    if tok.is_empty() { return None; }
    let mut v = 0u32;
    for &b in tok {
        if b < b'0' || b > b'9' { return None; }
        v = v.saturating_mul(10).saturating_add((b - b'0') as u32);
    }
    Some(v)
}

fn icmp_error_text(t: i32, code: i32) -> &'static [u8] {
    match (t, code) {
        (3, 0) => b"Destination Net Unreachable",
        (3, 1) => b"Destination Host Unreachable",
        (3, 2) => b"Destination Protocol Unreachable",
        (3, 3) => b"Destination Port Unreachable",
        (3, 4) => b"Fragmentation needed",
        (3, 9) | (3, 10) | (3, 13) => b"Communication administratively prohibited",
        (3, _) => b"Destination Unreachable",
        (11, _) => b"Time to live exceeded",
        _ => b"ICMP error",
    }
}

fn cmd_ping(args: &[u8]) {
    let mut target: &[u8] = b"";
    let mut count = 4u32;
    let mut rest = args;
    loop {
        let (tok, r) = split_first_word(rest);
        if tok.is_empty() { break; }
        rest = r;
        if tok == b"-c" {
            let (n, r2) = split_first_word(rest);
            rest = r2;
            match parse_count(n) {
                Some(v) if v >= 1 && v <= 1000 => count = v,
                _ => { puts(b"ping: invalid count\n"); return; }
            }
        } else if target.is_empty() {
            target = tok;
        } else {
            match parse_count(tok) {
                Some(v) if v >= 1 && v <= 1000 => count = v,
                _ => { puts(b"ping: invalid count\n"); return; }
            }
        }
    }
    if target.is_empty() {
        puts(b"Usage: ping <host|address|URL> [count]   (or -c <count>)\n");
        puts(b"  e.g. ping 1.1.1.1    ping example.com    ping https://www.bbc.co.uk/news\n");
        return;
    }

    let (dst_ip, name, name_len) = match resolve_target(target, b"ping") {
        Some(v) => v,
        None => return,
    };
    puts(b"PING ");
    puts(&name[..name_len]);
    puts(b" (");
    print_ipv4(dst_ip);
    puts(b") 56(84) bytes of data.\n");

    let mut received = 0u32;
    let mut errors = 0u32;
    let mut sent = 0u32;
    let (mut rtt_min, mut rtt_max, mut rtt_sum) = (u32::MAX, 0u32, 0u32);
    for seq in 1..=count {
        sent += 1;
        let mut r = PingResult { status: 0, rtt_ms: 0, ttl: 0, from_ip: 0, icmp_type: 0, icmp_code: 0 };
        let res = unsafe { net_ping_ex(dst_ip, seq as u16, 2000, &mut r as *mut PingResult) };
        if res == 0 && r.status == 0 {
            received += 1;
            rtt_min = rtt_min.min(r.rtt_ms);
            rtt_max = rtt_max.max(r.rtt_ms);
            rtt_sum += r.rtt_ms;
            puts(b"64 bytes from ");
            print_ipv4(r.from_ip);
            puts(b": icmp_seq=");
            print_u32(seq);
            puts(b" ttl=");
            print_u32(r.ttl);
            puts(b" time=");
            print_u32(r.rtt_ms);
            puts(b" ms\n");
        } else if res == 0 {
            errors += 1;
            puts(b"From ");
            print_ipv4(r.from_ip);
            puts(b" icmp_seq=");
            print_u32(seq);
            puts(b" ");
            puts(icmp_error_text(r.icmp_type, r.icmp_code));
            puts(b"\n");
        } else if res == -110 {
            puts(b"Request timed out for icmp_seq ");
            print_u32(seq);
            puts(b"\n");
        } else {
            puts(b"ping: ");
            puts(net_error_text(res));
            puts(b"\n");
            if res == -100 { break; }
        }
        if seq < count {
            // Pace requests about one per second, like other ping tools.
            let wait = if res == 0 && r.status == 0 { 1000u32.saturating_sub(r.rtt_ms) } else { 0 };
            if wait > 0 { unsafe { msecwait(wait); } }
        }
    }

    puts(b"--- ");
    puts(&name[..name_len]);
    puts(b" ping statistics ---\n");
    print_u32(sent);
    puts(b" packets transmitted, ");
    print_u32(received);
    puts(b" received, ");
    if errors > 0 {
        puts(b"+");
        print_u32(errors);
        puts(b" errors, ");
    }
    print_u32(if sent > 0 { (sent - received) * 100 / sent } else { 0 });
    puts(b"% packet loss\n");
    if received > 0 {
        puts(b"rtt min/avg/max = ");
        print_u32(rtt_min);
        puts(b"/");
        print_u32(rtt_sum / received);
        puts(b"/");
        print_u32(rtt_max);
        puts(b" ms\n");
    }
}

fn cmd_nslookup(args: &[u8]) {
    let (target, _) = split_first_word(args);
    if target.is_empty() {
        puts(b"Usage: nslookup <host|URL>\n");
        return;
    }
    let mut info = NetInfo {
        available: 0, link_up: 0, mac: [0; 6],
        ip: 0, netmask: 0, gateway: 0, dns: 0,
        rx_packets: 0, tx_packets: 0, hw_name: [0; 32],
    };
    unsafe { net_get_info(&mut info as *mut NetInfo); }
    puts(b"Server:  ");
    if info.dns != 0 { print_ipv4(info.dns); } else { puts(b"8.8.8.8 (fallback)"); }
    puts(b"\n");
    if let Some((ip, name, name_len)) = resolve_target(target, b"nslookup") {
        puts(b"Name:    ");
        puts(&name[..name_len]);
        puts(b"\nAddress: ");
        print_ipv4(ip);
        puts(b"\n");
    }
}

/// Splits the argument string a built-in gets back into words, undoing the
/// quoting join_args applied.
fn split_words(args: &[u8]) -> Vec<Vec<u8>> {
    let mut words = Vec::new();
    let mut cur: Vec<u8> = Vec::new();
    let mut in_word = false;
    let mut i = 0;
    while i < args.len() {
        let c = args[i];
        match c {
            b' ' | b'\t' | b'\n' => {
                if in_word { words.push(core::mem::take(&mut cur)); in_word = false; }
            }
            b'\'' => {
                in_word = true;
                i += 1;
                while i < args.len() && args[i] != b'\'' { cur.push(args[i]); i += 1; }
            }
            b'"' => {
                in_word = true;
                i += 1;
                while i < args.len() && args[i] != b'"' {
                    if args[i] == b'\\' && i + 1 < args.len() { i += 1; }
                    cur.push(args[i]);
                    i += 1;
                }
            }
            b'\\' if i + 1 < args.len() => { in_word = true; i += 1; cur.push(args[i]); }
            _ => { in_word = true; cur.push(c); }
        }
        i += 1;
    }
    if in_word { words.push(cur); }
    words
}

fn filter_error(msg: &[&[u8]]) {
    let mut m = Vec::new();
    for part in msg { m.extend_from_slice(part); }
    m.push(b'\n');
    script::Host::err(&mut CykHost, &m);
}

/// FILE, or with "-" the pipeline's input, read a chunk at a time: built-ins
/// that stream (cat, wc, head, tail) handle input of any size this way.
struct Input {
    file: Option<VfsFile>,
    offset: u32,
}

impl Input {
    fn open(name: &[u8]) -> Option<Input> {
        if name == b"-" { return Some(Input { file: None, offset: 0 }); }
        let c = cpath(name);
        let mut f = core::mem::MaybeUninit::<VfsFile>::uninit();
        unsafe {
            if vfs_find_file(c.as_ptr(), f.as_mut_ptr()) != 0 { return None; }
            let f = f.assume_init();
            if f.attributes & 0x10 != 0 { return None; }
            Some(Input { file: Some(f), offset: 0 })
        }
    }

    /// Some(0) at the end; None on an error (or, for "-", no pipeline input).
    fn read(&mut self, buf: &mut [u8]) -> Option<usize> {
        match &self.file {
            None => {
                let n = unsafe { syscall_pipe_read(buf.as_mut_ptr(), buf.len() as u32) };
                if n < 0 { None } else { Some(n as usize) }
            }
            Some(f) => {
                if self.offset >= f.size { return Some(0); }
                let want = (buf.len() as u32).min(f.size - self.offset);
                let n = unsafe { vfs_read_at(f, self.offset, buf.as_mut_ptr(), want) };
                if n <= 0 { return None; }
                self.offset += n as u32;
                Some(n as usize)
            }
        }
    }
}

/// Calls `f` with each line of FILE (or "-"), without its newline, as
/// text_lines() splits them, until `f` returns false. False when the input
/// cannot be read.
fn read_lines(name: &[u8], f: &mut dyn FnMut(&[u8]) -> bool) -> bool {
    let Some(mut input) = Input::open(name) else { return false; };
    let mut chunk = [0u8; 4096];
    let mut line: Vec<u8> = Vec::new();
    loop {
        let n = match input.read(&mut chunk) {
            None => return false,
            Some(0) => break,
            Some(n) => n,
        };
        let mut start = 0;
        for i in 0..n {
            if chunk[i] != b'\n' { continue; }
            let more = if line.is_empty() {
                f(&chunk[start..i])
            } else {
                line.extend_from_slice(&chunk[start..i]);
                let r = f(&line);
                line.clear();
                r
            };
            if !more { return true; }
            start = i + 1;
        }
        if line.try_reserve(n - start).is_err() { return false; }
        line.extend_from_slice(&chunk[start..n]);
    }
    if !line.is_empty() { f(&line); }
    true
}

/// Writes to standard output; false once a capture can take no more.
fn write_out(b: &[u8]) -> bool {
    unsafe {
        if PIPE_CAPTURE_ACTIVE {
            return syscall_pipe_write(b.as_ptr(), b.len() as u32) as usize == b.len();
        }
        for &c in b { kernel_print_char(c); }
    }
    true
}

/// The contents of FILE, or with "-" the pipeline's input (all of it).
fn filter_input(name: &[u8]) -> Option<Vec<u8>> {
    if name != b"-" { return shell_read_file(name); }
    let mut out = Vec::new();
    let mut chunk = [0u8; 4096];
    loop {
        let n = unsafe { syscall_pipe_read(chunk.as_mut_ptr(), chunk.len() as u32) };
        if n < 0 { return if out.is_empty() { None } else { Some(out) }; }
        if n == 0 { return Some(out); }
        if out.try_reserve(n as usize).is_err() { return None; }
        out.extend_from_slice(&chunk[..n as usize]);
    }
}

/// The lines of TEXT, without their newlines (a final newline ends the
/// last line rather than starting an empty one).
fn text_lines(text: &[u8]) -> impl Iterator<Item = &[u8]> {
    let body = if text.last() == Some(&b'\n') { &text[..text.len() - 1] } else { text };
    body.split(|&c| c == b'\n').filter(move |_| !text.is_empty())
}

/// The number in "-n N", "-nN" or "-N" (head and tail).
fn line_count_arg(w: &[u8]) -> Option<usize> {
    if w.is_empty() || !w.iter().all(|c| c.is_ascii_digit()) { return None; }
    let mut n = 0usize;
    for &c in w { n = n.saturating_mul(10).saturating_add((c - b'0') as usize); }
    Some(n)
}

// Built-in Command: grep [-ivcnlqhHF] [-e PATTERN]... PATTERN [FILE...]
// PATTERN is literal text (not a regular expression).
fn cmd_grep(args: &[u8]) {
    let words = split_words(args);
    let (mut icase, mut invert, mut count, mut number, mut names_only, mut quiet) = (false, false, false, false, false, false);
    let mut with_name: Option<bool> = None;
    let mut patterns: Vec<Vec<u8>> = Vec::new();
    let mut i = 0;
    while i < words.len() {
        let w = &words[i];
        if w == b"--" { i += 1; break; }
        if w.len() < 2 || w[0] != b'-' { break; }
        let mut k = 1;
        while k < w.len() {
            match w[k] {
                b'i' | b'y' => icase = true,
                b'v' => invert = true,
                b'c' => count = true,
                b'n' => number = true,
                b'l' => names_only = true,
                b'q' | b's' => quiet = true,
                b'h' => with_name = Some(false),
                b'H' => with_name = Some(true),
                b'F' | b'G' | b'E' => {}
                b'e' => {
                    if k + 1 < w.len() { patterns.push(w[k + 1..].to_vec()); }
                    else if i + 1 < words.len() { i += 1; patterns.push(words[i].clone()); }
                    else { filter_error(&[b"grep: -e needs a pattern"]); unsafe { BUILTIN_STATUS = 2; } return; }
                    k = w.len();
                    continue;
                }
                _ => {
                    filter_error(&[b"usage: grep [-ivcnlqhH] [-e PATTERN] PATTERN [FILE...]"]);
                    unsafe { BUILTIN_STATUS = 2; }
                    return;
                }
            }
            k += 1;
        }
        i += 1;
    }
    if patterns.is_empty() {
        if i >= words.len() {
            filter_error(&[b"usage: grep [-ivcnlqhH] [-e PATTERN] PATTERN [FILE...]"]);
            unsafe { BUILTIN_STATUS = 2; }
            return;
        }
        patterns.push(words[i].clone());
        i += 1;
    }
    if icase { for p in patterns.iter_mut() { p.make_ascii_lowercase(); } }
    let files: Vec<Vec<u8>> = if i < words.len() { words[i..].to_vec() } else { alloc::vec![b"-".to_vec()] };
    let show_name = with_name.unwrap_or(files.len() > 1);
    let mut any = false;
    let mut error = false;
    let mut lower: Vec<u8> = Vec::new();
    'files: for f in &files {
        let text = match filter_input(f) {
            Some(t) => t,
            None => {
                if !quiet { filter_error(&[b"grep: cannot read ", if f == b"-" { b"input" } else { &f[..] }]); }
                error = true;
                continue;
            }
        };
        let label: &[u8] = if f == b"-" { b"(standard input)" } else { f };
        let mut matched = 0u32;
        for (n, line) in text_lines(&text).enumerate() {
            let hay: &[u8] = if icase {
                lower.clear();
                lower.extend_from_slice(line);
                lower.make_ascii_lowercase();
                &lower
            } else { line };
            let hit = patterns.iter().any(|p| p.is_empty() || (p.len() <= hay.len() && hay.windows(p.len()).any(|w| w == &p[..])));
            if hit == invert { continue; }
            matched += 1;
            any = true;
            if quiet { break 'files; }
            if names_only { break; }
            if count { continue; }
            if show_name { puts(label); puts(b":"); }
            if number { print_u32(n as u32 + 1); puts(b":"); }
            puts(line);
            puts(b"\n");
        }
        if quiet { continue; }
        if names_only {
            if matched > 0 { puts(label); puts(b"\n"); }
        } else if count {
            if show_name { puts(label); puts(b":"); }
            print_u32(matched);
            puts(b"\n");
        }
    }
    // Status: 0 a line was selected, 1 none was, 2 an error (unless -q found one).
    unsafe { BUILTIN_STATUS = if any && (quiet || !error) { 0 } else if error { 2 } else { 1 }; }
}

/// head and tail: [-n N | -N] [FILE...]
fn head_tail(args: &[u8], tail: bool) {
    let name: &[u8] = if tail { b"tail" } else { b"head" };
    let words = split_words(args);
    let mut n = 10usize;
    let mut i = 0;
    while i < words.len() {
        let w = &words[i];
        if w == b"--" { i += 1; break; }
        if w.len() < 2 || w[0] != b'-' { break; }
        let value = if w == b"-n" {
            i += 1;
            words.get(i).and_then(|v| line_count_arg(v))
        } else if w.starts_with(b"-n") {
            line_count_arg(&w[2..])
        } else {
            line_count_arg(&w[1..])
        };
        match value {
            Some(v) => n = v,
            None => {
                filter_error(&[b"usage: ", name, b" [-n LINES] [FILE...]"]);
                fail();
                return;
            }
        }
        i += 1;
    }
    let files: Vec<Vec<u8>> = if i < words.len() { words[i..].to_vec() } else { alloc::vec![b"-".to_vec()] };
    for (k, f) in files.iter().enumerate() {
        if files.len() > 1 {
            if k > 0 { puts(b"\n"); }
            puts(b"==> "); puts(f); puts(b" <==\n");
        }
        // A line at a time: the input may be far larger than memory.
        let ok = if tail {
            let mut last: alloc::collections::VecDeque<Vec<u8>> = alloc::collections::VecDeque::new();
            let ok = read_lines(f, &mut |line: &[u8]| {
                if n == 0 { return true; }
                if last.len() == n { last.pop_front(); }
                last.push_back(line.to_vec());
                true
            });
            if ok { for line in &last { puts(line); puts(b"\n"); } }
            ok
        } else {
            let mut left = n;
            read_lines(f, &mut |line: &[u8]| {
                if left == 0 { return false; }
                puts(line);
                puts(b"\n");
                left -= 1;
                left > 0
            })
        };
        if !ok {
            filter_error(&[name, b": cannot read ", if f == b"-" { b"input" } else { &f[..] }]);
            fail();
        }
    }
}

fn cmd_head(args: &[u8]) { head_tail(args, false); }
fn cmd_tail(args: &[u8]) { head_tail(args, true); }

// Built-in Command: help
fn cmd_help(_args: &[u8]) {
    puts(b"\nAvailable CykShell Commands:\n");
    for cmd in COMMANDS {
        if cmd.description.is_empty() {
            continue; // Skip uppercase aliases
        }
        puts(b"  ");
        puts(cmd.name);
        let mut pad = cmd.name.len();
        while pad < 12 {
            unsafe { print_char(b' '); }
            pad += 1;
        }
        puts(b"- ");
        puts(cmd.description);
        puts(b"\n");
    }

    // Also list external user commands from USERCMDS.TXT
    unsafe { list_user_commands(); }

    puts(b"\nShell language (as in POSIX sh; also in scripts and /bin/sh):\n");
    puts(b"  if/then/elif/else/fi  while/until/do/done  for x in ...; do ...; done\n");
    puts(b"  case x in a|b) ...;; esac   name() { ...; }   local  return  break\n");
    puts(b"  $x ${x:-default} ${#x} ${x%.c}  $(command)  $((1 + 2))  $? $# $@ $1\n");
    puts(b"  a | b   a && b   a || b   a; b   { ...; }   ( ... )   > >> < 2> 2>&1 <<EOF\n");
    puts(b"  test/[ ]  printf  read  set  export  unset  shift  eval  .  getopts  trap\n");
    puts(b"\n");
}

fn cmd_run(_args: &[u8]) {
    puts(b"Usage: run <script> [arguments]\n");
}

fn cmd_wait(_args: &[u8]) {
    let mut status = 0i32;
    let pid: u32;
    unsafe {
        core::arch::asm!(
            "int 0x80",
            inout("eax") SYS_WAIT => pid,
            in("ebx") (&mut status as *mut i32 as u32)
        );
    }
    if pid == u32::MAX {
        puts(b"wait: no exited application to collect\n");
    } else {
        puts(b"[process ");
        print_u32(pid);
        puts(b"] exit status ");
        if status < 0 {
            print_char(b'-');
            print_u32(status.wrapping_neg() as u32);
        } else {
            print_u32(status as u32);
        }
        print_char(b'\n');
    }
}

// Configurable Command Registry Table
// Space is reserved below for future built-ins and user applications!
pub static COMMANDS: &[Command] = &[
    Command {
        name: b"run",
        description: b"Run a shell script (e.g. run startup.SHE)",
        handler: cmd_run,
    },
    Command {
        name: b"wait",
        description: b"Collect the most recently exited app's status",
        handler: cmd_wait,
    },
    Command {
        name: b"WAIT",
        description: b"",
        handler: cmd_wait,
    },
    Command {
        name: b"RUN",
        description: b"",
        handler: cmd_run,
    },
    Command {
        name: b"help",
        description: b"Display this list of recognized commands",
        handler: cmd_help,
    },
    Command {
        name: b"HELP",
        description: b"",
        handler: cmd_help,
    },
    Command {
        name: b"clear",
        description: b"Clear the terminal display",
        handler: cmd_clear,
    },
    Command {
        name: b"CLEAR",
        description: b"",
        handler: cmd_clear,
    },
    Command {
        name: b"dir",
        description: b"List files and directories in current volume",
        handler: cmd_dir,
    },
    Command {
        name: b"DIR",
        description: b"",
        handler: cmd_dir,
    },
    Command {
        name: b"rm",
        description: b"Delete a file from the disk (e.g. rm file.txt)",
        handler: cmd_rm,
    },
    Command {
        name: b"RM",
        description: b"",
        handler: cmd_rm,
    },
    Command {
        name: b"del",
        description: b"Delete a file (alias for rm)",
        handler: cmd_rm,
    },
    Command {
        name: b"DEL",
        description: b"",
        handler: cmd_rm,
    },
    Command {
        name: b"touch",
        description: b"Create an empty file or touch file",
        handler: cmd_touch,
    },
    Command {
        name: b"TOUCH",
        description: b"",
        handler: cmd_touch,
    },
    Command {
        name: b"cp",
        description: b"Copy a file (e.g. cp src.txt dst.txt)",
        handler: cmd_cp,
    },
    Command {
        name: b"CP",
        description: b"",
        handler: cmd_cp,
    },
    Command {
        name: b"wc",
        description: b"Count lines, words and bytes (wc [-lwc] [file...])",
        handler: cmd_wc,
    },
    Command {
        name: b"WC",
        description: b"",
        handler: cmd_wc,
    },
    Command {
        name: b"hexdump",
        description: b"Display hex and ASCII dump of a file",
        handler: cmd_hexdump,
    },
    Command {
        name: b"HEXDUMP",
        description: b"",
        handler: cmd_hexdump,
    },
    Command {
        name: b"reboot",
        description: b"Reboot the operating system",
        handler: cmd_reboot,
    },
    Command {
        name: b"REBOOT",
        description: b"",
        handler: cmd_reboot,
    },
    Command {
        name: b"shutdown",
        description: b"Power off the virtual machine",
        handler: cmd_shutdown,
    },
    Command {
        name: b"SHUTDOWN",
        description: b"",
        handler: cmd_shutdown,
    },
    Command {
        name: b"exit",
        description: b"Exit the shell (shutdown)",
        handler: cmd_shutdown,
    },
    Command {
        name: b"EXIT",
        description: b"",
        handler: cmd_shutdown,
    },
    Command {
        name: b"mkdir",
        description: b"Create a directory (e.g. mkdir docs)",
        handler: cmd_mkdir,
    },
    Command {
        name: b"MKDIR",
        description: b"",
        handler: cmd_mkdir,
    },
    Command {
        name: b"rmdir",
        description: b"Remove an empty directory (e.g. rmdir docs)",
        handler: cmd_rmdir,
    },
    Command {
        name: b"RMDIR",
        description: b"",
        handler: cmd_rmdir,
    },
    Command {
        name: b"cd",
        description: b"Change current directory (e.g. cd docs, cd ..)",
        handler: cmd_cd,
    },
    Command {
        name: b"CD",
        description: b"",
        handler: cmd_cd,
    },
    Command {
        name: b"pwd",
        description: b"Print current working directory",
        handler: cmd_pwd,
    },
    Command {
        name: b"PWD",
        description: b"",
        handler: cmd_pwd,
    },
    Command {
        name: b"ls",
        description: b"List files in the current or a given directory (ls /usr/bin)",
        handler: cmd_ls,
    },
    Command {
        name: b"LS",
        description: b"",
        handler: cmd_ls,
    },
    Command {
        name: b"less",
        description: b"View a file with scrolling (e.g. less file.txt)",
        handler: cmd_less,
    },
    Command {
        name: b"LESS",
        description: b"",
        handler: cmd_less,
    },
    Command {
        name: b"cat",
        description: b"Concatenate and print files (e.g. cat file.txt)",
        handler: cmd_cat,
    },
    Command { name: b"echo", description: b"Print text (e.g. echo hello)", handler: cmd_echo },
    Command { name: b"ECHO", description: b"", handler: cmd_echo },
    Command { name: b"id", description: b"Show the current numeric UID and GID", handler: cmd_id },
    Command { name: b"ID", description: b"", handler: cmd_id },
    Command { name: b"whoami", description: b"Show the current user identity", handler: cmd_whoami },
    Command { name: b"WHOAMI", description: b"", handler: cmd_whoami },
    Command { name: b"chmod", description: b"Set file mode using octal permissions", handler: cmd_chmod },
    Command { name: b"CHMOD", description: b"", handler: cmd_chmod },
    Command { name: b"chown", description: b"Set numeric file owner and group (root only)", handler: cmd_chown },
    Command { name: b"CHOWN", description: b"", handler: cmd_chown },
    Command { name: b"umask", description: b"Show or set the file creation mask", handler: cmd_umask },
    Command { name: b"UMASK", description: b"", handler: cmd_umask },
    Command { name: b"stat", description: b"Show file mode, owner, group, and size", handler: cmd_stat },
    Command { name: b"STAT", description: b"", handler: cmd_stat },
    Command { name: b"access", description: b"Check read, write, or execute access", handler: cmd_access },
    Command { name: b"ACCESS", description: b"", handler: cmd_access },
    Command { name: b"runas", description: b"Run an app with numeric UID/GID (root only)", handler: cmd_runas },
    Command { name: b"RUNAS", description: b"", handler: cmd_runas },
    Command { name: b"users", description: b"List local accounts", handler: cmd_users },
    Command { name: b"USERS", description: b"", handler: cmd_users },
    Command { name: b"useradd", description: b"Create a local account (root only)", handler: cmd_useradd },
    Command { name: b"USERADD", description: b"", handler: cmd_useradd },
    Command { name: b"userdel", description: b"Delete a local account (root only)", handler: cmd_userdel },
    Command { name: b"USERDEL", description: b"", handler: cmd_userdel },
    Command { name: b"usermod", description: b"Change sudo access (root only)", handler: cmd_usermod },
    Command { name: b"USERMOD", description: b"", handler: cmd_usermod },
    Command { name: b"passwd", description: b"Set an account password", handler: cmd_passwd },
    Command { name: b"PASSWD", description: b"", handler: cmd_passwd },
    Command { name: b"su", description: b"Switch to a local account", handler: cmd_su },
    Command { name: b"SU", description: b"", handler: cmd_su },
    Command { name: b"sudo", description: b"Run a command as root", handler: cmd_sudo },
    Command { name: b"SUDO", description: b"", handler: cmd_sudo },
    Command { name: b"login", description: b"Log in as a local account", handler: cmd_login },
    Command { name: b"LOGIN", description: b"", handler: cmd_login },
    Command { name: b"logout", description: b"Log out and return to the login manager", handler: cmd_logout },
    Command { name: b"LOGOUT", description: b"", handler: cmd_logout },
    Command { name: b"who", description: b"Show the currently logged-in user", handler: cmd_who },
    Command { name: b"WHO", description: b"", handler: cmd_who },
    Command { name: b"groups", description: b"Show group memberships for the current user", handler: cmd_groups },
    Command { name: b"GROUPS", description: b"", handler: cmd_groups },
    Command { name: b"ps", description: b"List scheduled kernel/user tasks", handler: cmd_ps },
    Command { name: b"PS", description: b"", handler: cmd_ps },
    Command { name: b"ifconfig", description: b"Show or configure network interface", handler: cmd_ifconfig },
    Command { name: b"IFCONFIG", description: b"", handler: cmd_ifconfig },
    Command { name: b"dhcp", description: b"Acquire IPv4 configuration via DHCP", handler: cmd_dhcp },
    Command { name: b"DHCP", description: b"", handler: cmd_dhcp },
    Command { name: b"ping", description: b"Send ICMP echo requests to a host, address or URL", handler: cmd_ping },
    Command { name: b"nslookup", description: b"Resolve a host name with DNS", handler: cmd_nslookup },
    Command { name: b"PING", description: b"", handler: cmd_ping },
    Command { name: b"grep", description: b"Print lines containing text (grep [-ivcnlq] text [file...])", handler: cmd_grep },
    Command { name: b"GREP", description: b"", handler: cmd_grep },
    Command { name: b"head", description: b"Print the first lines (head [-n N] [file...])", handler: cmd_head },
    Command { name: b"HEAD", description: b"", handler: cmd_head },
    Command { name: b"tail", description: b"Print the last lines (tail [-n N] [file...])", handler: cmd_tail },
    Command { name: b"TAIL", description: b"", handler: cmd_tail },
    Command {
        name: b"CAT",
        description: b"",
        handler: cmd_cat,
    },
    // Future user applications or additional built-ins can be registered here!
];

fn is_she_file(name: &[u8]) -> bool {
    let len = name.len();
    len >= 4 && name[len - 4] == b'.' &&
        (name[len - 3] == b'S' || name[len - 3] == b's') &&
        (name[len - 2] == b'H' || name[len - 2] == b'h') &&
        (name[len - 1] == b'E' || name[len - 1] == b'e')
}

// =========================================================================
// The command language (script.rs) on CykShell
// =========================================================================
//
// CykShell runs everything in this one task, so a pipeline runs its stages
// one after another, each writing into a buffer the next one reads, and
// $(...) collects output the same way. The kernel keeps the current
// standard input, output and error routing (syscall_pipe_*); the shell
// saves and restores it around each nested pipeline, capture and
// redirection.

/// Mirrors syscall_pipe_state_t in src/kernel/syscall.h.
#[repr(C)]
#[derive(Clone, Copy)]
struct PipeState {
    input: *const u8,
    input_len: u32,
    input_pos: u32,
    output: *mut u8,
    output_capacity: u32,
    output_len: u32,
    active: i32,
    err_mode: i32,
    err: *mut u8,
    err_capacity: u32,
    err_len: u32,
    input_spool: *mut SpoolRaw,
    output_spool: *mut SpoolRaw,
    err_spool: *mut SpoolRaw,
}

/// The kernel's syscall_spool_t (opaque).
#[repr(C)]
struct SpoolRaw { _private: [u8; 0] }

/// What a pipeline stage or redirection writes: a kernel spool, in page
/// frames, so it can hold far more than the kernel heap.
struct Spool(*mut SpoolRaw);

/// The most a pipe or a redirection to a file keeps.
const SPOOL_LIMIT: u32 = 32 * 1024 * 1024;
/// The most a command substitution keeps: its text lives on the kernel heap
/// (4 MiB, shared with the kernel), where the script engine copies it again.
const SUBST_LIMIT: u32 = 64 * 1024;

impl Spool {
    /// A spool that keeps up to `limit` bytes; 0 discards everything.
    fn new(limit: u32) -> Option<Spool> {
        let p = unsafe { syscall_spool_create(limit) };
        if p.is_null() { None } else { Some(Spool(p)) }
    }
    fn full(&self) -> bool { unsafe { syscall_spool_full(self.0) != 0 } }
    fn to_vec(&self) -> Option<Vec<u8>> {
        let n = unsafe { syscall_spool_length(self.0) } as usize;
        let mut v: Vec<u8> = Vec::new();
        if v.try_reserve_exact(n).is_err() { return None; }
        unsafe {
            let got = syscall_spool_read(self.0, 0, v.as_mut_ptr(), n as u32) as usize;
            v.set_len(got.min(n));
        }
        Some(v)
    }
    fn write_file(&self, path: &[u8], append: bool) -> bool {
        if is_dev_null(path) { return true; }
        let c = cpath(path);
        unsafe { syscall_spool_write_file(c.as_ptr(), self.0, append as i32) == 0 }
    }
}

impl Drop for Spool {
    fn drop(&mut self) { unsafe { syscall_spool_destroy(self.0) } }
}

/// Standard error of a command whose standard output is a pipe or capture
/// (state `s`): when it was "standard output" (2>&1) of the enclosing
/// command, it goes there, not into the new pipe.
fn err_to_enclosing_output(s: &mut PipeState, outer: &PipeState) {
    if s.err_mode != ERR_OUTPUT { return; }
    if outer.active != 0 && !outer.output_spool.is_null() {
        s.err_mode = ERR_BUFFER;
        s.err = core::ptr::null_mut();
        s.err_spool = outer.output_spool;
    } else {
        s.err_mode = ERR_CONSOLE;
    }
}

const ERR_CONSOLE: i32 = 0;
const ERR_DISCARD: i32 = 1;
const ERR_OUTPUT: i32 = 2;
const ERR_BUFFER: i32 = 3;
/// Output collected from one pipeline stage, $(...) or redirection.
/// An empty standard input (< /dev/null and the like).
static EMPTY_INPUT: u8 = 0;

static mut INTERRUPTED: bool = false;
static mut SCRIPT_DEPTH: u32 = 0;
/// A line typed for `read` when standard input is the keyboard.
static mut KEY_LINE: Vec<u8> = Vec::new();
static mut KEY_POS: usize = 0;
static mut LIST_NAMES: *mut Vec<Vec<u8>> = core::ptr::null_mut();

fn pipe_state() -> PipeState {
    let mut s = core::mem::MaybeUninit::<PipeState>::uninit();
    unsafe {
        syscall_pipe_get_state(s.as_mut_ptr());
        s.assume_init()
    }
}

fn set_pipe_state(s: &PipeState) {
    unsafe {
        syscall_pipe_set_state(s);
        PIPE_CAPTURE_ACTIVE = s.active != 0 && (!s.output.is_null() || !s.output_spool.is_null());
    }
}

fn cpath(p: &[u8]) -> Vec<u8> {
    let mut v = Vec::with_capacity(p.len() + 1);
    v.extend_from_slice(p);
    v.push(0);
    v
}

fn is_dev_null(p: &[u8]) -> bool {
    p.len() == 9 && p.iter().zip(b"/DEV/NULL".iter()).all(|(&a, &b)| a.to_ascii_uppercase() == b)
}

/// Joins words into the argument string that built-ins and the program
/// loader split again, quoting words that need it.
fn join_args(words: &[Vec<u8>]) -> Vec<u8> {
    let mut s = Vec::new();
    for (i, w) in words.iter().enumerate() {
        if i > 0 { s.push(b' '); }
        let plain = !w.is_empty() && w.iter().all(|&c| !matches!(c, b' ' | b'\t' | b'\n' | b'\'' | b'"' | b'\\'));
        if plain {
            s.extend_from_slice(w);
        } else {
            s.push(b'\'');
            for &c in w.iter() {
                if c == b'\'' { s.extend_from_slice(b"'\\''"); } else { s.push(c); }
            }
            s.push(b'\'');
        }
    }
    s
}

fn shell_read_file(path: &[u8]) -> Option<Vec<u8>> {
    let c = cpath(path);
    let mut f = core::mem::MaybeUninit::<VfsFile>::uninit();
    unsafe {
        if vfs_find_file(c.as_ptr(), f.as_mut_ptr()) != 0 { return None; }
        let size = f.assume_init().size as usize;
        // The kernel heap is small: a file too big for it is an error, not a
        // failed allocation (which would stop the shell).
        let mut buf: Vec<u8> = Vec::new();
        if buf.try_reserve_exact(size + 1).is_err() { return None; }
        buf.resize(size + 1, 0);
        let n = vfs_read_file_by_name(c.as_ptr(), buf.as_mut_ptr(), (size + 1) as u32);
        if n < 0 { return None; }
        buf.truncate(n as usize);
        Some(buf)
    }
}


extern "C" fn list_names_callback(name: *const u8, _size: u32, _is_dir: u8) {
    unsafe {
        if name.is_null() || LIST_NAMES.is_null() { return; }
        let mut n = 0;
        while *name.add(n) != 0 && n < 255 { n += 1; }
        (*LIST_NAMES).push(core::slice::from_raw_parts(name, n).to_vec());
    }
}

/// The variables programs get by default (overridden by exported shell
/// variables). The shell is their terminal, so it also advertises the
/// terminal type (TERM) and character set (LANG) that terminal.rs implements.
fn default_env() -> Vec<Vec<u8>> {
    let mut name = [0u8; 24];
    if !username_for_uid(unsafe { permissions_uid() }, &mut name) {
        name[..4].copy_from_slice(b"user");
    }
    let name_len = name.iter().position(|&b| b == 0).unwrap_or(name.len());
    let user = &name[..name_len];
    // Home directory: /HOME/<NAME>, or / if it does not exist.
    let mut home = b"/HOME/".to_vec();
    for &c in user { home.push(c.to_ascii_uppercase()); }
    if !home_exists(&home) { home = b"/".to_vec(); }
    let mut cwd = [0u8; 256];
    let cwd_len = unsafe { vfs_getcwd(cwd.as_mut_ptr(), cwd.len() as u32) };
    let cwd: &[u8] = if cwd_len > 0 { &cwd[..cwd_len as usize] } else { b"/" };
    let cat = |a: &[u8], b: &[u8]| { let mut v = a.to_vec(); v.extend_from_slice(b); v };
    alloc::vec![
        b"PATH=/USR/BIN:/BIN:/usr/bin".to_vec(),
        cat(b"HOME=", &home),
        cat(b"USER=", user),
        cat(b"LOGNAME=", user),
        b"SHELL=/BIN/SHELL.BIN".to_vec(),
        b"TERM=xterm".to_vec(),
        b"LANG=C.UTF-8".to_vec(),
        b"TMPDIR=/TMP".to_vec(),
        cat(b"PWD=", cwd),
        // Trusted root certificates for TLS (OpenSSL convention).
        b"SSL_CERT_FILE=/ETC/SSL/CA-CERTIFICATES.CRT".to_vec(),
    ]
}

fn home_exists(home: &[u8]) -> bool {
    let c = cpath(home);
    let mut probe = core::mem::MaybeUninit::<VfsFile>::uninit();
    unsafe { vfs_find_file(c.as_ptr(), probe.as_mut_ptr()) == 0 }
}

/// Builds the environment for the next program: the defaults, then `vars`
/// (NAME=value strings) replacing or adding to them.
fn set_program_environment(vars: &[Vec<u8>]) {
    let mut env = default_env();
    for v in vars {
        let eq = v.iter().position(|&c| c == b'=').unwrap_or(v.len());
        match env.iter().position(|e| e.len() > eq && e[..eq] == v[..eq] && e[eq] == b'=') {
            Some(i) => env[i] = v.clone(),
            None => env.push(v.clone()),
        }
    }
    // The loader keeps at most 32 variables in 2 KiB.
    let mut strings: Vec<Vec<u8>> = Vec::new();
    let mut bytes = 0;
    for e in env {
        if strings.len() == 32 || bytes + e.len() + 1 > 2048 { break; }
        bytes += e.len() + 1;
        strings.push(cpath(&e));
    }
    let ptrs: Vec<*const u8> = strings.iter().map(|s| s.as_ptr()).collect();
    unsafe { let _ = usercmd_set_environment(ptrs.as_ptr(), ptrs.len() as i32); }
}

/// Asks for the password of a sudo-capable account (root needs none).
fn sudo_authorized() -> bool {
    let uid = unsafe { permissions_uid() };
    if uid == 0 { return true; }
    let mut name = [0u8; 24];
    let mut gid = 0;
    let mut flags = 0;
    if !username_for_uid(uid, &mut name) ||
        unsafe { accounts_lookup(name.as_ptr(), core::ptr::null_mut(), &mut gid, &mut flags) } != 0 || flags & 1 == 0 {
        puts(b"sudo: account is not authorized\n");
        return false;
    }
    let (mut password, len) = read_secret(b"Password: ");
    password[len] = 0;
    if unsafe { accounts_authenticate(name.as_ptr(), password.as_ptr()) } != 0 {
        puts(b"sudo: authentication failed\n");
        return false;
    }
    true
}

struct CykHost;

impl CykHost {
    /// Runs a script file with its own positional parameters; `exit` in
    /// it ends the script.
    fn run_script(&mut self, sh: &mut script::Shell, file: &[u8], args: &[Vec<u8>]) -> i32 {
        if unsafe { SCRIPT_DEPTH } >= 8 {
            puts(b"CykShell: scripts nested too deeply\n");
            return 2;
        }
        let c = cpath(file);
        if file.len() >= 255 || unsafe { permissions_check(c.as_ptr(), 1) } != 0 {
            puts(b"CykShell: script permission denied: ");
            puts(file);
            puts(b"\n");
            return 126;
        }
        let text = match shell_read_file(file) {
            Some(t) => t,
            None => {
                puts(b"CykShell: cannot open script: ");
                puts(file);
                puts(b"\n");
                return 127;
            }
        };
        let mut new_args = alloc::vec![file.to_vec()];
        new_args.extend(args.iter().cloned());
        let saved = core::mem::replace(&mut sh.args, new_args);
        let interactive = core::mem::replace(&mut sh.interactive, false);
        unsafe { SCRIPT_DEPTH += 1; }
        let r = sh.exec_text(self, &text);
        unsafe { SCRIPT_DEPTH -= 1; }
        sh.interactive = interactive;
        sh.args = saved;
        match r {
            Ok(s) => s,
            Err(script::Flow::Exit(s)) | Err(script::Flow::Error(s)) | Err(script::Flow::Return(s)) => s,
            Err(_) => 0,
        }
    }
}

impl CykHost {
    /// Writes what a redirection collected into its file.
    fn finish_file(&mut self, path: &[u8], sp: &Spool, append: bool) {
        use script::Host;
        if !sp.write_file(path, append) {
            let mut m = b"CykShell: cannot write ".to_vec();
            m.extend_from_slice(path);
            m.push(b'\n');
            self.err(&m);
        } else if sp.full() {
            let mut m = b"CykShell: the output to ".to_vec();
            m.extend_from_slice(path);
            m.extend_from_slice(b" was cut at 32 MiB\n");
            self.err(&m);
        }
    }
}

impl script::Host for CykHost {
    fn out(&mut self, b: &[u8]) {
        unsafe {
            if PIPE_CAPTURE_ACTIVE {
                syscall_pipe_write(b.as_ptr(), b.len() as u32);
            } else {
                for &c in b { kernel_print_char(c); }
            }
        }
    }

    fn err(&mut self, b: &[u8]) {
        let s = pipe_state();
        if s.active != 0 && s.err_mode != ERR_CONSOLE {
            // Redirected: the kernel routes it as it does a program's.
            unsafe { syscall_write_stderr(b.as_ptr(), b.len() as u32); }
            return;
        }
        for &c in b { unsafe { kernel_print_char(c); } }
    }

    fn read_byte(&mut self) -> Option<u8> {
        let s = pipe_state();
        if s.active != 0 && (!s.input.is_null() || !s.input_spool.is_null()) {
            let mut c = 0u8;
            return if unsafe { syscall_pipe_read(&mut c, 1) } == 1 { Some(c) } else { None };
        }
        unsafe {
            let line = &mut *core::ptr::addr_of_mut!(KEY_LINE);
            if KEY_POS < line.len() {
                KEY_POS += 1;
                return Some(line[KEY_POS - 1]);
            }
            line.clear();
            KEY_POS = 0;
            loop {
                let c = get_char();
                match c {
                    b'\n' | b'\r' => { kernel_print_char(b'\n'); line.push(b'\n'); break; }
                    0x08 | 0x7f => if line.pop().is_some() { kernel_print_char(0x08); kernel_print_char(b' '); kernel_print_char(0x08); },
                    0x04 => if line.is_empty() { return None; } else { break; },
                    0x03 => { puts(b"^C\n"); INTERRUPTED = true; return None; }
                    32..=126 | b'\t' => { kernel_print_char(c); line.push(c); }
                    _ => {}
                }
            }
            KEY_POS = 1;
            Some(line[0])
        }
    }

    fn run(&mut self, sh: &mut script::Shell, argv: &[Vec<u8>], env: &[Vec<u8>], _exec: bool) -> i32 {
        let mut name: &[u8] = &argv[0];
        // "./edit.bin" names the program in this directory.
        if name.len() > 2 && name[0] == b'.' && (name[1] == b'/' || name[1] == b'\\') && !name[2..].contains(&b'/') {
            name = &name[2..];
        }
        if is_she_file(name) {
            return self.run_script(sh, name, &argv[1..]);
        }
        if name == b"run" || name == b"RUN" {
            if argv.len() < 2 {
                puts(b"Usage: run <script> [arguments]\n");
                return 2;
            }
            return self.run_script(sh, &argv[1], &argv[2..]);
        }
        if name == b"sudo" || name == b"SUDO" {
            if argv.len() < 2 {
                puts(b"Usage: sudo <command> [arguments]\n");
                return 2;
            }
            if !sudo_authorized() { return 1; }
            let (uid, gid) = unsafe { (permissions_uid(), permissions_gid()) };
            unsafe { permissions_set_identity(0, 0); }
            let st = sh.run_argv(self, &argv[1..]);
            unsafe { permissions_set_identity(uid, gid); }
            return st;
        }
        if (name == b"less" || name == b"LESS") && argv.len() >= 2 && self.stat(&argv[1]).is_none() {
            // less COMMAND...: page the command's output
            let (_, out) = {
                let words = &argv[1..];
                self.capture(sh, &mut |sh: &mut script::Shell, h: &mut dyn script::Host| sh.run_argv(h, words))
            };
            let outer = pipe_state();
            let mut s = outer;
            s.active = 1;
            s.input = if out.is_empty() { &EMPTY_INPUT } else { out.as_ptr() };
            s.input_len = out.len() as u32;
            s.input_pos = 0;
            s.input_spool = core::ptr::null_mut();
            set_pipe_state(&s);
            cmd_less(b"");
            set_pipe_state(&outer);
            return 0;
        }
        for cmd in COMMANDS {
            if bytes_eq(cmd.name, name) {
                let args = join_args(&argv[1..]);
                unsafe { BUILTIN_STATUS = 0; }
                (cmd.handler)(&args);
                return unsafe { BUILTIN_STATUS };
            }
        }
        // A program.
        let args = join_args(&argv[1..]);
        if name.len() >= 127 || args.len() >= 8000 {
            self.err(b"CykShell: command line is too long\n");
            return 126;
        }
        let cmd = cpath(name);
        let cargs = cpath(&args);
        set_program_environment(&sh.environ(env));
        if unsafe { exec_user_command(cmd.as_ptr(), cargs.as_ptr()) } == 0 {
            let mut m = b"CykShell: command not found: ".to_vec();
            m.extend_from_slice(name);
            m.extend_from_slice(b"\nType 'help' to view available commands.\n");
            self.err(&m);
            return 127;
        }
        let st = unsafe { usercmd_last_status() } & 0xff;
        if st == 130 { unsafe { INTERRUPTED = true; } }
        st
    }

    fn pipeline(&mut self, sh: &mut script::Shell, n: usize, stage: &mut dyn FnMut(&mut script::Shell, &mut dyn script::Host, usize) -> i32) -> i32 {
        // The stages run one after the other: each one's output is kept in a
        // spool and becomes the next one's input.
        let mut outer = pipe_state();
        let mut prev: Option<Spool> = None;
        let mut st = 0;
        for i in 0..n {
            let last = i + 1 == n;
            let mut s = outer;
            s.active = 1;
            if let Some(p) = &prev {
                s.input = core::ptr::null();
                s.input_len = 0;
                s.input_pos = 0;
                s.input_spool = p.0;
            }
            let mut out: Option<Spool> = None;
            if !last {
                let Some(sp) = Spool::new(SPOOL_LIMIT) else {
                    self.err(b"CykShell: out of memory for a pipe\n");
                    return 1;
                };
                s.output = core::ptr::null_mut();
                s.output_capacity = 0;
                s.output_len = 0;
                s.output_spool = sp.0;
                out = Some(sp);
                err_to_enclosing_output(&mut s, &outer);
            }
            set_pipe_state(&s);
            st = stage(sh, self, i);
            let after = pipe_state();
            if i == 0 { outer.input_pos = after.input_pos; }
            if last { outer.output_len = after.output_len; }
            set_pipe_state(&outer);
            if !last { prev = out; }
            if unsafe { INTERRUPTED } { break; }
        }
        st
    }

    fn capture(&mut self, sh: &mut script::Shell, f: &mut dyn FnMut(&mut script::Shell, &mut dyn script::Host) -> i32) -> (i32, Vec<u8>) {
        let mut outer = pipe_state();
        let Some(sp) = Spool::new(SUBST_LIMIT) else {
            self.err(b"CykShell: out of memory for $(...)\n");
            return (1, Vec::new());
        };
        let mut s = outer;
        s.active = 1;
        s.output = core::ptr::null_mut();
        s.output_capacity = 0;
        s.output_len = 0;
        s.output_spool = sp.0;
        err_to_enclosing_output(&mut s, &outer);
        set_pipe_state(&s);
        let st = f(sh, self);
        let after = pipe_state();
        outer.input_pos = after.input_pos;
        set_pipe_state(&outer);
        if sp.full() {
            self.err(b"CykShell: the output of $(...) was cut at 64 KiB\n");
        }
        match sp.to_vec() {
            Some(v) => (st, v),
            None => {
                self.err(b"CykShell: out of memory for the output of $(...)\n");
                (st, Vec::new())
            }
        }
    }

    fn redirect(&mut self, sh: &mut script::Shell, io: &[script::Io], keep: bool, f: &mut dyn FnMut(&mut script::Shell, &mut dyn script::Host) -> script::R) -> script::R {
        use script::IoKind;
        if keep && !io.is_empty() {
            self.err(b"CykShell: exec redirections are not supported\n");
            return Ok(1);
        }
        let mut outer = pipe_state();
        let mut s = outer;
        s.active = 1;
        let mut input: Option<Vec<u8>> = None;
        let mut out_file: Option<(Vec<u8>, bool)> = None;
        let mut out_discard = false;
        let mut out_to_err = false;
        let mut err_file: Option<(Vec<u8>, bool)> = None;
        // 2>&1 while standard output was still the command's own: errors go
        // there even if a later redirection moves standard output (2>&1 >f).
        let mut err_to_old_out = false;
        for r in io {
            match (r.fd, &r.kind) {
                (0, IoKind::Read(p)) | (0, IoKind::ReadWrite(p)) => {
                    match if is_dev_null(p) { Some(Vec::new()) } else { shell_read_file(p) } {
                        Some(d) => input = Some(d),
                        None => {
                            let mut m = b"CykShell: cannot open ".to_vec();
                            m.extend_from_slice(p);
                            m.push(b'\n');
                            self.err(&m);
                            return Ok(1);
                        }
                    }
                }
                (0, IoKind::Here(d)) => input = Some(d.clone()),
                (0, IoKind::Close) => input = Some(Vec::new()),
                (1, IoKind::Write(p)) | (1, IoKind::Append(p)) | (1, IoKind::ReadWrite(p)) => {
                    let append = matches!(r.kind, IoKind::Append(_));
                    out_to_err = false;
                    if is_dev_null(p) { out_discard = true; out_file = None; } else { out_discard = false; out_file = Some((p.clone(), append)); }
                }
                (1, IoKind::Close) => { out_discard = true; out_file = None; }
                (1, IoKind::Dup(2)) => { out_to_err = true; out_discard = false; out_file = None; }
                (2, IoKind::Write(p)) | (2, IoKind::Append(p)) | (2, IoKind::ReadWrite(p)) => {
                    let append = matches!(r.kind, IoKind::Append(_));
                    err_to_old_out = false;
                    if is_dev_null(p) { s.err_mode = ERR_DISCARD; err_file = None; } else { s.err_mode = ERR_BUFFER; err_file = Some((p.clone(), append)); }
                }
                (2, IoKind::Close) => { s.err_mode = ERR_DISCARD; err_file = None; err_to_old_out = false; }
                (2, IoKind::Dup(1)) => {
                    // 2>&1: errors go where output goes now
                    err_to_old_out = false;
                    if out_discard { s.err_mode = ERR_DISCARD; err_file = None; }
                    else if let Some(f) = &out_file { s.err_mode = ERR_BUFFER; err_file = Some(f.clone()); }
                    else if out_to_err { /* 1>&2 2>&1: both stay on standard error */ }
                    else { s.err_mode = ERR_OUTPUT; err_file = None; err_to_old_out = true; }
                }
                _ => {}
            }
        }
        if let Some(d) = &input {
            s.input = if d.is_empty() { &EMPTY_INPUT } else { d.as_ptr() };
            s.input_len = d.len() as u32;
            s.input_pos = 0;
            s.input_spool = core::ptr::null_mut();
        }
        let mut out_sp: Option<Spool> = None;
        if out_file.is_some() || out_discard {
            let Some(sp) = Spool::new(if out_discard { 0 } else { SPOOL_LIMIT }) else {
                self.err(b"CykShell: out of memory for a redirection\n");
                return Ok(1);
            };
            s.output = core::ptr::null_mut();
            s.output_capacity = 0;
            s.output_len = 0;
            s.output_spool = sp.0;
            out_sp = Some(sp);
        } else if out_to_err {
            s.output = core::ptr::null_mut();
            s.output_capacity = 0;
            s.output_len = 0;
            s.output_spool = core::ptr::null_mut();
        }
        // Standard output was redirected after 2>&1: errors keep going where
        // standard output went before, the enclosing pipe or capture, or the
        // console.
        if err_to_old_out && (out_file.is_some() || out_discard || out_to_err) {
            err_to_enclosing_output(&mut s, &outer);
        }
        let mut err_sp: Option<Spool> = None;
        let err_same_file = match (&out_file, &err_file) { (Some(a), Some(b)) => a.0 == b.0, _ => false };
        if err_same_file {
            // >file 2>&1: one spool for both
            s.err_mode = ERR_OUTPUT;
        } else if err_file.is_some() {
            let Some(sp) = Spool::new(SPOOL_LIMIT) else {
                self.err(b"CykShell: out of memory for a redirection\n");
                return Ok(1);
            };
            s.err = core::ptr::null_mut();
            s.err_capacity = 0;
            s.err_len = 0;
            s.err_spool = sp.0;
            err_sp = Some(sp);
        }
        set_pipe_state(&s);
        let r = f(sh, self);
        let after = pipe_state();
        if input.is_none() { outer.input_pos = after.input_pos; }
        if out_file.is_none() && !out_discard && !out_to_err { outer.output_len = after.output_len; }
        set_pipe_state(&outer);
        if let (Some((p, append)), Some(sp)) = (&out_file, &out_sp) {
            self.finish_file(p, sp, *append);
        }
        if let (Some((p, append)), Some(sp)) = (&err_file, &err_sp) {
            self.finish_file(p, sp, *append);
        }
        r
    }

    fn wait(&mut self, _sh: &mut script::Shell, _pid: i32) -> i32 {
        cmd_wait(b"");
        0
    }

    fn list_dir(&mut self, dir: &[u8]) -> Option<Vec<Vec<u8>>> {
        let mut names: Vec<Vec<u8>> = Vec::new();
        let c = cpath(dir);
        let r = unsafe {
            LIST_NAMES = &mut names;
            let r = vfs_list_directory(c.as_ptr(), list_names_callback);
            LIST_NAMES = core::ptr::null_mut();
            r
        };
        if r < 0 { None } else { Some(names) }
    }

    fn stat(&mut self, path: &[u8]) -> Option<script::Stat> {
        let c = cpath(path);
        let mut f = core::mem::MaybeUninit::<VfsFile>::uninit();
        unsafe {
            if vfs_find_file(c.as_ptr(), f.as_mut_ptr()) != 0 { return None; }
            let f = f.assume_init();
            let (mut mode, mut uid, mut gid) = (0u32, 0u32, 0u32);
            let dir = if permissions_get(c.as_ptr(), &mut mode, &mut uid, &mut gid) == 0 {
                mode & 0o170000 == 0o040000
            } else {
                f.attributes & 0x10 != 0
            };
            Some(script::Stat { dir, size: f.size as u64, mode })
        }
    }

    fn access(&mut self, path: &[u8], mode: u32) -> bool {
        let c = cpath(path);
        unsafe { permissions_check(c.as_ptr(), mode) == 0 }
    }

    fn chdir(&mut self, path: &[u8]) -> bool {
        let c = cpath(path);
        unsafe { vfs_chdir(c.as_ptr()) == 0 }
    }

    fn getcwd(&mut self) -> Vec<u8> {
        let mut buf = [0u8; 256];
        let n = unsafe { vfs_getcwd(buf.as_mut_ptr(), buf.len() as u32) };
        if n > 0 { buf[..n as usize].to_vec() } else { b"/".to_vec() }
    }

    fn read_file(&mut self, path: &[u8]) -> Option<Vec<u8>> {
        shell_read_file(path)
    }

    fn lookup(&mut self, _sh: &script::Shell, name: &[u8]) -> Option<Vec<u8>> {
        if COMMANDS.iter().any(|c| bytes_eq(c.name, name)) || name == b"run" || name == b"sudo" {
            return Some(Vec::new());
        }
        let upper: Vec<u8> = name.iter().map(|c| c.to_ascii_uppercase()).collect();
        let mut candidates: Vec<Vec<u8>> = Vec::new();
        if name.contains(&b'/') {
            candidates.push(name.to_vec());
            let mut b = name.to_vec();
            b.extend_from_slice(b".BIN");
            candidates.push(b);
        } else {
            for dir in [&b"/USR/BIN/"[..], &b"/BIN/"[..]] {
                let mut p = dir.to_vec();
                p.extend_from_slice(&upper);
                candidates.push(p.clone());
                p.extend_from_slice(b".BIN");
                candidates.push(p);
            }
            let mut p = b"/usr/bin/".to_vec();
            p.extend_from_slice(name);
            candidates.push(p);
        }
        candidates.into_iter().find(|p| self.stat(p).map(|s| !s.dir).unwrap_or(false))
    }

    fn default_var(&mut self, name: &[u8]) -> Option<Vec<u8>> {
        for e in default_env() {
            if e.len() > name.len() && e.starts_with(name) && e[name.len()] == b'=' {
                return Some(e[name.len() + 1..].to_vec());
            }
        }
        None
    }

    fn interrupted(&mut self, looping: bool) -> bool {
        unsafe {
            if !INTERRUPTED && (looping || SCRIPT_DEPTH > 0) {
                // Ctrl+C reaches the shell as a key while no program runs.
                while has_key() != 0 {
                    if get_char() == 0x03 {
                        puts(b"^C\n");
                        INTERRUPTED = true;
                    }
                }
            }
            INTERRUPTED
        }
    }

    fn isatty(&mut self, fd: i32) -> bool {
        let s = pipe_state();
        match fd {
            0 => s.active == 0 || (s.input.is_null() && s.input_spool.is_null()),
            1 => s.active == 0 || (s.output.is_null() && s.output_spool.is_null()),
            2 => s.active == 0 || s.err_mode == ERR_CONSOLE,
            _ => false,
        }
    }

    fn max_depth(&self) -> u32 { 24 }
    fn fold_case(&self) -> bool { true }
    fn as_dyn(&mut self) -> &mut dyn script::Host { self }
}

/// Runs the shell's startup file, /ETC/AUTOEXEC.SHE, if there is one.
fn run_startup_script(sh: &mut script::Shell) {
    const AUTOEXEC_PATH: &[u8] = b"/ETC/AUTOEXEC.SHE";
    if CykHost.stat(AUTOEXEC_PATH).is_some() {
        let _ = CykHost.run_script(sh, AUTOEXEC_PATH, &[]);
    }
}

// =========================================================================
// Main Interactive Shell Loop (Level 3 Entry Point)
// =========================================================================

// The input line and the command history live in the heap buffers (LINE_BUF!,
// HISTORY!): the kernel image's BSS is limited.
const LINE_MAX: usize = 1024;
const MAX_HISTORY: usize = 12;
const SCREEN_COLS: i32 = 80;
const SCREEN_ROWS: i32 = 25;

/// Moves the cursor to `offset` characters after the start of the input line,
/// following wraps; scrolls (and moves the line start up) if that position is
/// below the screen.
fn place(start_x: i32, start_y: &mut i32, offset: usize) {
    let pos = start_x + offset as i32;
    let mut row = *start_y + pos / SCREEN_COLS;
    unsafe {
        while row >= SCREEN_ROWS {
            set_cursor_pos(SCREEN_COLS - 1, SCREEN_ROWS - 1);
            print_char(b'\n');
            *start_y -= 1;
            row -= 1;
        }
        set_cursor_pos(pos % SCREEN_COLS, row);
    }
}

/// After `printed` characters were written from the line start, accounts for
/// the screen having scrolled.
fn fix_scroll(start_x: i32, start_y: &mut i32, printed: usize) {
    if printed == 0 { return; }
    let last_row = *start_y + (start_x + printed as i32 - 1) / SCREEN_COLS;
    if last_row >= SCREEN_ROWS { *start_y -= last_row - (SCREEN_ROWS - 1); }
}

/// Redraws the input line from its start, blanking `old_len - len` trailing
/// cells, and leaves the cursor at `cursor`.
fn redraw(start_x: i32, start_y: &mut i32, len: usize, old_len: usize, cursor: usize) {
    unsafe {
        place(start_x, start_y, 0);
        for i in 0..len { print_char(LINE_BUF!()[i]); }
        let mut printed = len;
        while printed < old_len { print_char(b' '); printed += 1; }
        fix_scroll(start_x, start_y, printed);
    }
    place(start_x, start_y, cursor);
}
static mut HISTORY_LENS: [usize; MAX_HISTORY] = [0; MAX_HISTORY];
static mut HISTORY_COUNT: usize = 0;

// Autocomplete list
const AUTOCOMPLETE_LIST: &[&[u8]] = &[
    b"help",
    b"wait",
    b"clear",
    b"dir",
    b"rm",
    b"del",
    b"reboot",
    b"shutdown",
    b"exit",
    b"edit",
    b"vi",
    b"hello",
    b"sysdemo",
    b"touch",
    b"cp",
    b"wc",
    b"hexdump",
    b"mkdir",
    b"rmdir",
    b"cd",
    b"pwd",
    b"ls",
    b"less",
    b"cat",
    b"soundtest",
    b"gfxdemo",
    b"id",
    b"whoami",
    b"chmod",
    b"chown",
    b"umask",
    b"stat",
    b"access",
    b"runas",
    b"users",
    b"useradd",
    b"userdel",
    b"usermod",
    b"passwd",
    b"su",
    b"sudo",
    b"login",
    b"who",
    b"groups",
];

const PATH_COMPLETION_CAPACITY: usize = 128;
static mut PATH_COMPLETION_COUNT: usize = 0;
static mut PATH_COMPLETION_NAMES: [[u8; 13]; PATH_COMPLETION_CAPACITY] =
    [[0; 13]; PATH_COMPLETION_CAPACITY];
static mut PATH_COMPLETION_LENGTHS: [u8; PATH_COMPLETION_CAPACITY] =
    [0; PATH_COMPLETION_CAPACITY];
static mut PATH_COMPLETION_DIRS: [u8; PATH_COMPLETION_CAPACITY] =
    [0; PATH_COMPLETION_CAPACITY];

extern "C" fn path_completion_callback(name_ptr: *const u8, _size: u32, is_dir: u8) {
    if name_ptr.is_null() { return; }
    unsafe {
        if PATH_COMPLETION_COUNT >= PATH_COMPLETION_CAPACITY { return; }
        let mut len = 0;
        while len < 12 && *name_ptr.add(len) != 0 { len += 1; }
        if len == 0 || (len == 1 && *name_ptr == b'.') ||
           (len == 2 && *name_ptr == b'.' && *name_ptr.add(1) == b'.') { return; }

        let index = PATH_COMPLETION_COUNT;
        for i in 0..len { PATH_COMPLETION_NAMES[index][i] = *name_ptr.add(i); }
        PATH_COMPLETION_LENGTHS[index] = len as u8;
        PATH_COMPLETION_DIRS[index] = is_dir;
        PATH_COMPLETION_COUNT += 1;
    }
}

fn complete_path_token(token: &[u8], output: &mut [u8; 128]) -> Option<usize> {
    let mut leaf_start = 0;
    let mut last_separator = None;
    for (i, &byte) in token.iter().enumerate() {
        if byte == b'/' || byte == b'\\' { last_separator = Some(i); }
    }
    let directory_path: &[u8] = if let Some(separator) = last_separator {
        leaf_start = separator + 1;
        if separator == 0 { &token[..1] } else { &token[..separator] }
    } else {
        &[]
    };
    if directory_path.len() >= 128 { return None; }

    let mut directory = [0u8; 128];
    for i in 0..directory_path.len() { directory[i] = directory_path[i]; }
    directory[directory_path.len()] = 0;

    unsafe {
        PATH_COMPLETION_COUNT = 0;
        let dir_ptr = if directory_path.is_empty() { core::ptr::null() } else { directory.as_ptr() };
        if vfs_list_directory(dir_ptr, path_completion_callback) < 0 { return None; }

        let prefix = &token[leaf_start..];
        let mut first_match = None;
        let mut match_count = 0usize;
        let mut common_len = 0usize;
        for index in 0..PATH_COMPLETION_COUNT {
            let candidate_len = PATH_COMPLETION_LENGTHS[index] as usize;
            if candidate_len < prefix.len() { continue; }
            let mut matches = true;
            for i in 0..prefix.len() {
                if PATH_COMPLETION_NAMES[index][i].to_ascii_lowercase() !=
                   prefix[i].to_ascii_lowercase() {
                    matches = false;
                    break;
                }
            }
            if !matches { continue; }

            if first_match.is_none() {
                first_match = Some(index);
                common_len = candidate_len;
            } else {
                let first = first_match.unwrap();
                common_len = common_len.min(candidate_len);
                let mut i = prefix.len();
                while i < common_len &&
                      PATH_COMPLETION_NAMES[first][i].to_ascii_lowercase() ==
                      PATH_COMPLETION_NAMES[index][i].to_ascii_lowercase() {
                    i += 1;
                }
                common_len = i;
            }
            match_count += 1;
        }

        let first = first_match?;
        if match_count == 1 {
            common_len = PATH_COMPLETION_LENGTHS[first] as usize;
        }
        // No common extension means Tab leaves the input untouched.
        if match_count > 1 && common_len <= prefix.len() { return None; }

        let suffix_len = if match_count == 1 { 1 } else { 0 };
        if leaf_start + common_len + suffix_len > 127 { return None; }

        let mut out_len = leaf_start;
        for i in 0..leaf_start { output[i] = token[i]; }
        for i in 0..common_len {
            output[out_len] = PATH_COMPLETION_NAMES[first][i];
            out_len += 1;
        }
        if match_count == 1 {
            if PATH_COMPLETION_DIRS[first] != 0 {
                output[out_len] = b'/';
                out_len += 1;
            } else {
                output[out_len] = b' ';
                out_len += 1;
            }
        }
        Some(out_len)
    }
}

fn print_shell_prompt() {
    // Show username@CykOS in color, then cwd
    let uid = unsafe { permissions_uid() };
    let mut name = [0u8; 24];
    if username_for_uid(uid, &mut name) {
        let name_len = name.iter().position(|&b| b == 0).unwrap_or(24);
        puts_color(&name[..name_len], 0x0A); // green
    } else if uid == 0 {
        puts_color(b"root", 0x0A);
    } else {
        puts_color(b"uid-", 0x0A);
        // Print uid digits in green
        let mut buf = [0u8; 10];
        let mut idx = 0;
        let mut n = uid;
        if n == 0 { buf[0] = b'0'; idx = 1; }
        else { while n > 0 { buf[idx] = b'0' + (n % 10) as u8; n /= 10; idx += 1; } }
        while idx > 0 { idx -= 1; puts_color(&buf[idx..idx+1], 0x0A); }
    }
    puts_color(b"@CykOS", 0x0B); // cyan
    puts(b":");

    let mut cwd_buf = [0u8; 128];
    let cwd_len = unsafe { vfs_getcwd(cwd_buf.as_mut_ptr(), 128) };
    if cwd_len > 0 {
        puts_color(&cwd_buf[..cwd_len as usize], 0x0E); // yellow
    } else {
        puts_color(b"/", 0x0E);
    }
    if uid == 0 {
        puts(b"# ");
    } else {
        puts(b"$ ");
    }
}

#[no_mangle]
pub extern "C" fn shell_main() -> ! {
    // The shell is the terminal for the programs it runs.
    terminal::init();
    puts(b"\n========================================\n");
    puts_color(b" CykOS Interactive Shell (CykShell v0.3)\n", 0x0A); // VGA Green
    puts(b" Type 'help' for available commands.\n");
    puts(b"========================================\n\n");

    // The command language's state: variables, functions, options.
    let mut sh = script::Shell::new(b"CykShell");
    run_startup_script(&mut sh);
    run_login_manager();
    sh.interactive = true;
    // Lines of a command that is not finished yet (if ... fi, a quote).
    let mut pending: Vec<u8> = Vec::new();

    loop {
        if pending.is_empty() {
            print_shell_prompt();
        } else {
            puts(b"> ");
        }

        let mut start_x: i32 = 0;
        let mut start_y: i32 = 0;
        unsafe { get_cursor_pos(&mut start_x, &mut start_y); }

        let mut line_len: usize = 0;
        let mut cursor_pos: usize = 0;
        let mut history_browse = unsafe { HISTORY_COUNT };
        let mut saved_scratch = [0u8; LINE_MAX];
        let mut saved_scratch_len = 0;

        loop {
            // Emacs/readline-style control keys map onto the editing keys.
            let c = match unsafe { get_char() } {
                0x01 => KEY_HOME,  // Ctrl+A
                0x05 => KEY_END,   // Ctrl+E
                0x02 => KEY_LEFT,  // Ctrl+B
                0x06 => KEY_RIGHT, // Ctrl+F
                0x10 => KEY_UP,    // Ctrl+P
                0x0E => KEY_DOWN,  // Ctrl+N
                0x7F => 0x08,      // DEL acts as Backspace
                other => other,
            };

            if c == 0x15 || c == 0x0B || c == 0x17 { // Ctrl+U, Ctrl+K, Ctrl+W
                unsafe {
                    let (from, to) = if c == 0x0B {
                        (cursor_pos, line_len)
                    } else if c == 0x15 {
                        (0, cursor_pos)
                    } else {
                        let mut start = cursor_pos;
                        while start > 0 && LINE_BUF!()[start - 1] == b' ' { start -= 1; }
                        while start > 0 && LINE_BUF!()[start - 1] != b' ' { start -= 1; }
                        (start, cursor_pos)
                    };
                    if to > from {
                        let removed = to - from;
                        for i in from..(line_len - removed) { LINE_BUF!()[i] = LINE_BUF!()[i + removed]; }
                        let old_len = line_len;
                        line_len -= removed;
                        cursor_pos = from;
                        redraw(start_x, &mut start_y, line_len, old_len, cursor_pos);
                    }
                }
                continue;
            }

            if c == 0x03 { // Ctrl+C
                puts(b"^C\n");
                line_len = 0;
                cursor_pos = 0;
                pending.clear();
                break;
            } else if c == 0x0C { // Ctrl+L: same clear action, then restore prompt and edit line
                cmd_clear(b"");
                print_shell_prompt();
                unsafe {
                    get_cursor_pos(&mut start_x, &mut start_y);
                    redraw(start_x, &mut start_y, line_len, line_len, cursor_pos);
                }
            } else if c == b'\n' || c == b'\r' {
                unsafe { print_char(b'\n'); }
                break;
            } else if c == KEY_LEFT {
                if cursor_pos > 0 {
                    cursor_pos -= 1;
                    place(start_x, &mut start_y, cursor_pos);
                }
            } else if c == KEY_RIGHT {
                if cursor_pos < line_len {
                    cursor_pos += 1;
                    place(start_x, &mut start_y, cursor_pos);
                }
            } else if c == KEY_HOME {
                cursor_pos = 0;
                place(start_x, &mut start_y, 0);
            } else if c == KEY_END {
                cursor_pos = line_len;
                place(start_x, &mut start_y, line_len);
            } else if c == KEY_UP {
                // Browse back in history
                unsafe {
                    if HISTORY_COUNT > 0 && history_browse > 0 {
                        let available = if HISTORY_COUNT > MAX_HISTORY { MAX_HISTORY } else { HISTORY_COUNT };
                        let min_allowed = HISTORY_COUNT - available;
                        if history_browse > min_allowed {
                            if history_browse == HISTORY_COUNT {
                                // Save current typed line
                                for i in 0..line_len { saved_scratch[i] = LINE_BUF!()[i]; }
                                saved_scratch_len = line_len;
                            }
                            history_browse -= 1;
                            let slot = history_browse % MAX_HISTORY;
                            let new_len = HISTORY_LENS[slot];
                            for i in 0..new_len { LINE_BUF!()[i] = HISTORY!()[slot][i]; }

                            redraw(start_x, &mut start_y, new_len, line_len, new_len);
                            line_len = new_len;
                            cursor_pos = new_len;
                        }
                    }
                }
            } else if c == KEY_DOWN {
                // Browse forward in history
                unsafe {
                    if history_browse < HISTORY_COUNT {
                        history_browse += 1;
                        let new_len = if history_browse == HISTORY_COUNT {
                            for i in 0..saved_scratch_len { LINE_BUF!()[i] = saved_scratch[i]; }
                            saved_scratch_len
                        } else {
                            let slot = history_browse % MAX_HISTORY;
                            let hlen = HISTORY_LENS[slot];
                            for i in 0..hlen { LINE_BUF!()[i] = HISTORY!()[slot][i]; }
                            hlen
                        };

                        redraw(start_x, &mut start_y, new_len, line_len, new_len);
                        line_len = new_len;
                        cursor_pos = new_len;
                    }
                }
            } else if c == b'\t' {
                // Complete the first token against command names, then resolve
                // later tokens (or explicit paths) against the current VFS dir.
                if line_len > 0 && cursor_pos == line_len {
                    unsafe {
                        let mut token_start = line_len;
                        while token_start > 0 && LINE_BUF!()[token_start - 1] != b' ' &&
                              LINE_BUF!()[token_start - 1] != b'\t' {
                            token_start -= 1;
                        }
                        let token = &LINE_BUF!()[token_start..line_len];
                        let explicit_path = token.iter().any(|&b| b == b'/' || b == b'\\');

                        if token_start > 0 || explicit_path {
                            let mut completed = [0u8; 128];
                            if let Some(completed_len) = complete_path_token(token, &mut completed) {
                                if completed_len > token.len() && token_start + completed_len < LINE_MAX - 1 {
                                    let old_len = line_len;
                                    for i in 0..completed_len {
                                        LINE_BUF!()[token_start + i] = completed[i];
                                    }
                                    line_len = token_start + completed_len;
                                    cursor_pos = line_len;
                                    redraw(start_x, &mut start_y, line_len, old_len, cursor_pos);
                                }
                            }
                        } else {
                            let prefix = &LINE_BUF!()[..line_len];
                            let mut match_candidate: Option<&[u8]> = None;
                            let mut match_count = 0;

                            for &cand in AUTOCOMPLETE_LIST {
                                if cand.len() >= prefix.len() && bytes_eq(&cand[..prefix.len()], prefix) {
                                    match_candidate = Some(cand);
                                    match_count += 1;
                                }
                            }

                            if match_count == 1 {
                                if let Some(cand) = match_candidate {
                                    for i in 0..cand.len() { LINE_BUF!()[i] = cand[i]; }
                                    LINE_BUF!()[cand.len()] = b' ';
                                    let new_len = cand.len() + 1;

                                    redraw(start_x, &mut start_y, new_len, line_len, new_len);
                                    line_len = new_len;
                                    cursor_pos = new_len;
                                }
                            }
                        }
                    }
                }
            } else if c == 0x08 { // Backspace
                unsafe {
                    if cursor_pos > 0 {
                        let mut i = cursor_pos - 1;
                        while i + 1 < line_len {
                            LINE_BUF!()[i] = LINE_BUF!()[i + 1];
                            i += 1;
                        }
                        line_len -= 1;
                        cursor_pos -= 1;
                        redraw(start_x, &mut start_y, line_len, line_len + 1, cursor_pos);
                    }
                }
            } else if c == KEY_DELETE { // Delete
                unsafe {
                    if cursor_pos < line_len {
                        let mut i = cursor_pos;
                        while i + 1 < line_len {
                            LINE_BUF!()[i] = LINE_BUF!()[i + 1];
                            i += 1;
                        }
                        line_len -= 1;
                        redraw(start_x, &mut start_y, line_len, line_len + 1, cursor_pos);
                    }
                }
            } else if c >= 32 && c <= 126 { // Printable ASCII range
                unsafe {
                    if line_len < LINE_BUF!().len() - 1 {
                        if cursor_pos == line_len {
                            LINE_BUF!()[line_len] = c;
                            line_len += 1;
                            cursor_pos += 1;
                            print_char(c);
                            fix_scroll(start_x, &mut start_y, line_len);
                        } else {
                            let mut i = line_len;
                            while i > cursor_pos {
                                LINE_BUF!()[i] = LINE_BUF!()[i - 1];
                                i -= 1;
                            }
                            LINE_BUF!()[cursor_pos] = c;
                            line_len += 1;
                            cursor_pos += 1;
                            redraw(start_x, &mut start_y, line_len, line_len, cursor_pos);
                        }
                    }
                }
            }
        }

        // Save command to history (if non-empty and not identical to previous)
        if line_len > 0 {
            unsafe {
                let is_dup = HISTORY_COUNT > 0 &&
                    HISTORY_LENS[(HISTORY_COUNT - 1) % MAX_HISTORY] == line_len &&
                    bytes_eq(&HISTORY!()[(HISTORY_COUNT - 1) % MAX_HISTORY][..line_len], &LINE_BUF!()[..line_len]);

                if !is_dup {
                    let slot = HISTORY_COUNT % MAX_HISTORY;
                    for i in 0..line_len {
                        HISTORY!()[slot][i] = LINE_BUF!()[i];
                    }
                    HISTORY_LENS[slot] = line_len;
                    HISTORY_COUNT += 1;
                }
            }
        }

        unsafe {
            if line_len == 0 && pending.is_empty() { continue; }
            pending.extend_from_slice(&LINE_BUF!()[..line_len]);
            pending.push(b'\n');
        }
        if script::incomplete(&pending) { continue; }
        let text = core::mem::take(&mut pending);
        unsafe { INTERRUPTED = false; }
        if sh.run(&mut CykHost, &text).is_err() {
            // `exit` typed at the prompt ends the session, as it always has.
            sh.exit_trap(&mut CykHost);
            cmd_shutdown(b"");
        }
    }
}

#[no_mangle]
pub extern "C" fn main(_argc: isize, _argv: *const *const u8) -> i32 {
    shell_main()
}
