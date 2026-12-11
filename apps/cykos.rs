//! CykOS Userland Application SDK (Rust)
//! 100% #![no_std] using the int 0x80 System Call Interface.

#![no_std]

/* App-local runtime helpers keep compiler support code inside the user image. */
#[path = "../src/user/syscall.rs"]
mod app_runtime;

// =========================================================================
// CykOS System Call Numbers (canonical list: libc/include/cykos/syscall.h;
// tests/test_syscall_abi.py checks that these match it)
// =========================================================================
pub const SYS_EXIT: u32       = 1;
pub const SYS_WAIT: u32       = 7;
pub const SYS_READ: u32       = 3;
pub const SYS_WRITE: u32      = 4;
pub const SYS_OPEN: u32       = 5;
pub const SYS_CLOSE: u32      = 6;
pub const SYS_UNLINK: u32     = 10;
pub const SYS_CHDIR: u32      = 12;
pub const SYS_LSEEK: u32      = 19;
pub const SYS_MKDIR: u32      = 39;
pub const SYS_RMDIR: u32      = 40;
pub const SYS_BRK: u32        = 45;
pub const SYS_SBRK: u32       = 112;
pub const SYS_CLEAR: u32      = 100;
pub const SYS_SET_CURSOR: u32 = 101;
pub const SYS_GET_KEY: u32    = 102;
pub const SYS_HAS_KEY: u32    = 103;
pub const SYS_SLEEP: u32      = 104;
pub const SYS_FAT_READ: u32   = 105;
pub const SYS_FAT_WRITE: u32  = 106;
pub const SYS_FAT_DELETE: u32 = 107;
pub const SYS_CYK_MKDIR: u32  = 118;
pub const SYS_CYK_RMDIR: u32  = 119;
pub const SYS_CYK_CHDIR: u32  = 120;
pub const SYS_CYK_GETCWD: u32 = 121;
pub const SYS_GETCWD: u32     = 183;
pub const SYS_SOUND_TONE: u32 = 184;
pub const SYS_SOUND_CHIME: u32 = 185;
pub const SYS_SOUND_SET_VOLUME: u32 = 192;
pub const SYS_SOUND_PLAY_SAMPLE: u32 = 193;
pub const SYS_SOUND_STOP: u32 = 194;
pub const SYS_SOUND_GET_CAPS: u32 = 195;
pub const SYS_SOUND_SPEAKER: u32 = 238;
pub const SYS_MSLEEP: u32     = 186;
pub const SYS_GFX_MODE: u32   = 187;
pub const SYS_GFX_PUTPIXEL: u32 = 188;
pub const SYS_GFX_RECT: u32   = 189;
pub const SYS_GFX_CLEAR: u32  = 190;
pub const SYS_GFX_FRAMEBUF: u32 = 191;
pub const SYS_GFX_INFO: u32 = 196;
pub const SYS_GFX_BITMAP: u32 = 197;
pub const SYS_TRY_GET_KEY: u32 = 198;
pub const SYS_GFX_PALETTE: u32 = 199;
pub const SYS_SETUID: u32    = 23;
pub const SYS_GETUID: u32    = 24;
pub const SYS_SETGID: u32    = 46;
pub const SYS_GETGID: u32    = 47;
pub const SYS_UMASK: u32     = 60;
pub const SYS_CHMOD: u32     = 15;
pub const SYS_ACCESS: u32    = 33;
pub const SYS_CHOWN: u32     = 182;

pub const FD_STDIN: u32  = 0;
pub const FD_STDOUT: u32 = 1;
pub const FD_STDERR: u32 = 2;
pub const O_RDONLY: u32 = 0;
pub const O_WRONLY: u32 = 1;
pub const O_RDWR: u32 = 2;
pub const O_CREAT: u32 = 0x40;
pub const O_EXCL: u32 = 0x80;
pub const O_TRUNC: u32 = 0x200;
pub const O_APPEND: u32 = 0x400;
pub const SEEK_SET: u32 = 0;
pub const SEEK_CUR: u32 = 1;
pub const SEEK_END: u32 = 2;

// =========================================================================
// Navigation & Special Key Codes
// =========================================================================
pub const KEY_UP: u8       = 0x80;
pub const KEY_DOWN: u8     = 0x81;
pub const KEY_LEFT: u8     = 0x82;
pub const KEY_RIGHT: u8    = 0x83;
pub const KEY_HOME: u8     = 0x84;
pub const KEY_END: u8      = 0x85;
pub const KEY_PAGEUP: u8   = 0x86;
pub const KEY_PAGEDOWN: u8 = 0x87;
pub const KEY_INSERT: u8   = 0x88;
pub const KEY_DELETE: u8   = 0x89;

// =========================================================================
// Low-Level int 0x80 Syscall Dispatchers
// =========================================================================
pub mod syscall {
    #[inline(always)]
    pub unsafe fn syscall0(num: u32) -> u32 {
        let ret: u32;
        core::arch::asm!(
            "int 0x80",
            inout("eax") num => ret,
            options(nostack)
        );
        ret
    }

    #[inline(always)]
    pub unsafe fn syscall1(num: u32, arg1: u32) -> u32 {
        let ret: u32;
        core::arch::asm!(
            "int 0x80",
            inout("eax") num => ret,
            in("ebx") arg1,
            options(nostack)
        );
        ret
    }

    #[inline(always)]
    pub unsafe fn syscall2(num: u32, arg1: u32, arg2: u32) -> u32 {
        let ret: u32;
        core::arch::asm!(
            "int 0x80",
            inout("eax") num => ret,
            in("ebx") arg1,
            in("ecx") arg2,
            options(nostack)
        );
        ret
    }

    #[inline(always)]
    pub unsafe fn syscall3(num: u32, arg1: u32, arg2: u32, arg3: u32) -> u32 {
        let ret: u32;
        core::arch::asm!(
            "int 0x80",
            inout("eax") num => ret,
            in("ebx") arg1,
            in("ecx") arg2,
            in("edx") arg3,
            options(nostack)
        );
        ret
    }
}

// =========================================================================
// Safe Userland API Wrappers
// =========================================================================

/// Clear the screen
pub fn clear() {
    unsafe { syscall::syscall0(SYS_CLEAR); }
}

/// Print a single character to standard output
pub fn putc(c: u8) {
    unsafe { syscall::syscall3(SYS_WRITE, FD_STDOUT, (&c as *const u8) as u32, 1); }
}

/// Print a byte slice to standard output
pub fn print_bytes(bytes: &[u8]) {
    if !bytes.is_empty() {
        unsafe {
            syscall::syscall3(SYS_WRITE, FD_STDOUT, bytes.as_ptr() as u32, bytes.len() as u32);
        }
    }
}

/// Print a string slice to standard output
pub fn print(s: &str) {
    print_bytes(s.as_bytes());
}

/// Print a string slice followed by a newline
pub fn println(s: &str) {
    print(s);
    putc(b'\n');
}

pub fn open(path: &str, flags: u32, mode: u32) -> Result<u32, i32> {
    let mut path_buf = [0u8; 128];
    if path.len() >= path_buf.len() { return Err(-1); }
    path_buf[..path.len()].copy_from_slice(path.as_bytes());
    let fd = unsafe {
        syscall::syscall3(SYS_OPEN, path_buf.as_ptr() as u32, flags, mode) as i32
    };
    if fd >= 0 { Ok(fd as u32) } else { Err(fd) }
}

pub fn read(fd: u32, buffer: &mut [u8]) -> Result<usize, i32> {
    let result = unsafe {
        syscall::syscall3(SYS_READ, fd, buffer.as_mut_ptr() as u32, buffer.len() as u32) as i32
    };
    if result >= 0 { Ok(result as usize) } else { Err(result) }
}

pub fn write(fd: u32, buffer: &[u8]) -> Result<usize, i32> {
    let result = unsafe {
        syscall::syscall3(SYS_WRITE, fd, buffer.as_ptr() as u32, buffer.len() as u32) as i32
    };
    if result >= 0 { Ok(result as usize) } else { Err(result) }
}

pub fn close(fd: u32) -> Result<(), i32> {
    let result = unsafe { syscall::syscall1(SYS_CLOSE, fd) as i32 };
    if result == 0 { Ok(()) } else { Err(result) }
}

pub fn lseek(fd: u32, offset: i32, whence: u32) -> Result<u32, i32> {
    let result = unsafe {
        syscall::syscall3(SYS_LSEEK, fd, offset as u32, whence) as i32
    };
    if result >= 0 { Ok(result as u32) } else { Err(result) }
}

/// Print an error message to standard error (rendered in Red)
pub fn print_err(s: &str) {
    if !s.is_empty() {
        unsafe {
            syscall::syscall3(SYS_WRITE, FD_STDERR, s.as_bytes().as_ptr() as u32, s.len() as u32);
        }
    }
}

/// Position the hardware text cursor
pub fn set_cursor(col: u8, row: u8) {
    unsafe { syscall::syscall2(SYS_SET_CURSOR, col as u32, row as u32); }
}

/// Read a single character from the keyboard (blocking)
pub fn read_char() -> u8 {
    unsafe { syscall::syscall0(SYS_GET_KEY) as u8 }
}

/// Poll for a translated character without blocking the caller.
pub fn try_read_char() -> Option<u8> {
    let result = unsafe { syscall::syscall0(SYS_TRY_GET_KEY) as i32 };
    if result < 0 { None } else { Some(result as u8) }
}

/// Check if a keystroke is pending
pub fn key_available() -> bool {
    unsafe { syscall::syscall0(SYS_HAS_KEY) as i32 > 0 }
}

/// Sleep for specified seconds
pub fn sleep(seconds: u32) {
    unsafe { syscall::syscall1(SYS_SLEEP, seconds); }
}

/// Sleep for specified milliseconds
pub fn msleep(milliseconds: u32) {
    unsafe { syscall::syscall1(SYS_MSLEEP, milliseconds); }
}

/// Read a file from FAT16 by name into a buffer
pub fn read_file(filename: &str, buf: &mut [u8]) -> Result<usize, i32> {
    let mut fname_buf = [0u8; 16];
    let len = if filename.len() < 15 { filename.len() } else { 15 };
    for i in 0..len {
        fname_buf[i] = filename.as_bytes()[i];
    }
    fname_buf[len] = 0;

    let res = unsafe {
        syscall::syscall3(SYS_FAT_READ, fname_buf.as_ptr() as u32, buf.as_mut_ptr() as u32, buf.len() as u32) as i32
    };

    if res >= 0 {
        Ok(res as usize)
    } else {
        Err(res)
    }
}

/// Write a file to FAT16 by name
pub fn write_file(filename: &str, data: &[u8]) -> Result<(), i32> {
    let mut fname_buf = [0u8; 16];
    let len = if filename.len() < 15 { filename.len() } else { 15 };
    for i in 0..len {
        fname_buf[i] = filename.as_bytes()[i];
    }
    fname_buf[len] = 0;

    let res = unsafe {
        syscall::syscall3(SYS_FAT_WRITE, fname_buf.as_ptr() as u32, data.as_ptr() as u32, data.len() as u32) as i32
    };

    if res == 0 {
        Ok(())
    } else {
        Err(res)
    }
}

/// Delete a file from FAT16 by name
pub fn delete_file(filename: &str) -> Result<(), i32> {
    let mut fname_buf = [0u8; 16];
    let len = if filename.len() < 15 { filename.len() } else { 15 };
    for i in 0..len {
        fname_buf[i] = filename.as_bytes()[i];
    }
    fname_buf[len] = 0;

    let res = unsafe {
        syscall::syscall1(SYS_FAT_DELETE, fname_buf.as_ptr() as u32) as i32
    };

    if res == 0 {
        Ok(())
    } else {
        Err(res)
    }
}

/// Create a new directory on FAT16
pub fn mkdir(path: &str) -> Result<(), i32> {
    let mut buf = [0u8; 64];
    let len = if path.len() < 63 { path.len() } else { 63 };
    for i in 0..len {
        buf[i] = path.as_bytes()[i];
    }
    buf[len] = 0;

    let res = unsafe {
        syscall::syscall1(SYS_MKDIR, buf.as_ptr() as u32) as i32
    };

    if res == 0 {
        Ok(())
    } else {
        Err(res)
    }
}

/// Remove an empty directory from FAT16
pub fn rmdir(path: &str) -> Result<(), i32> {
    let mut buf = [0u8; 64];
    let len = if path.len() < 63 { path.len() } else { 63 };
    for i in 0..len {
        buf[i] = path.as_bytes()[i];
    }
    buf[len] = 0;

    let res = unsafe {
        syscall::syscall1(SYS_RMDIR, buf.as_ptr() as u32) as i32
    };

    if res == 0 {
        Ok(())
    } else {
        Err(res)
    }
}

/// Change current working directory
pub fn chdir(path: &str) -> Result<(), i32> {
    let mut buf = [0u8; 64];
    let len = if path.len() < 63 { path.len() } else { 63 };
    for i in 0..len {
        buf[i] = path.as_bytes()[i];
    }
    buf[len] = 0;

    let res = unsafe {
        syscall::syscall1(SYS_CHDIR, buf.as_ptr() as u32) as i32
    };

    if res == 0 {
        Ok(())
    } else {
        Err(res)
    }
}

/// Get current working directory path string using POSIX/Linux i386 getcwd semantics.
pub fn getcwd(buf: &mut [u8]) -> Result<usize, i32> {
    let result = unsafe {
        syscall::syscall2(SYS_GETCWD, buf.as_mut_ptr() as u32, buf.len() as u32)
    };
    if result == 0 || result >= 0xFFFF_F001 {
        return Err(-1);
    }
    let mut length = 0;
    while length < buf.len() && buf[length] != 0 { length += 1; }
    Ok(length)
}

/// Exit the current program and return to the shell
pub fn exit(code: i32) -> ! {
    unsafe {
        syscall::syscall1(SYS_EXIT, code as u32);
        loop { core::arch::asm!("pause", options(nomem, nostack)); }
    }
}

/// Reap the most recently exited foreground app, returning (pid, exit code).
pub fn wait() -> Result<(u32, i32), i32> {
    let mut status = 0i32;
    let pid = unsafe { syscall::syscall1(SYS_WAIT, &mut status as *mut i32 as u32) };
    if pid == u32::MAX { Err(-1) } else { Ok((pid, status)) }
}

pub fn getuid() -> u32 { unsafe { syscall::syscall0(SYS_GETUID) } }
pub fn getgid() -> u32 { unsafe { syscall::syscall0(SYS_GETGID) } }
pub fn setuid(uid: u32) -> i32 { unsafe { syscall::syscall1(SYS_SETUID, uid) as i32 } }
pub fn setgid(gid: u32) -> i32 { unsafe { syscall::syscall1(SYS_SETGID, gid) as i32 } }
pub fn umask(mask: u32) -> u32 { unsafe { syscall::syscall1(SYS_UMASK, mask) } }
pub fn chmod(path: *const u8, mode: u32) -> i32 {
    unsafe { syscall::syscall2(SYS_CHMOD, path as u32, mode) as i32 }
}
pub fn chown(path: *const u8, uid: u32, gid: u32) -> i32 {
    unsafe { syscall::syscall3(SYS_CHOWN, path as u32, uid, gid) as i32 }
}
pub fn access(path: *const u8, mode: u32) -> i32 {
    unsafe { syscall::syscall2(SYS_ACCESS, path as u32, mode) as i32 }
}

/// Play a tone using the Level 2 sound driver (or PC speaker fallback)
pub fn sound_tone(freq: u32, ms: u32) -> i32 {
    unsafe {
        syscall::syscall2(SYS_SOUND_TONE, freq, ms) as i32
    }
}

/// Play the startup / alert chime using the Level 2 sound driver
pub fn sound_chime() -> i32 {
    unsafe {
        syscall::syscall0(SYS_SOUND_CHIME) as i32
    }
}

/// Set audio volume (0-100). Returns 0 on success, -1 if unsupported.
pub fn sound_set_volume(volume: u32) -> i32 {
    unsafe {
        syscall::syscall1(SYS_SOUND_SET_VOLUME, volume) as i32
    }
}

/// Play a digitized audio sample. `data` points to raw PCM bytes, `len` is
/// the byte count, `freq_hz` is the sample rate. Returns 0 on success,
/// -1 if the driver does not support sample playback.
pub fn sound_play_sample(data: *const u8, len: u32, freq_hz: u32) -> i32 {
    unsafe {
        syscall::syscall3(SYS_SOUND_PLAY_SAMPLE, data as u32, len, freq_hz) as i32
    }
}

/// Stop all audio output. Returns 0 on success.
pub fn sound_stop() -> i32 {
    unsafe {
        syscall::syscall0(SYS_SOUND_STOP) as i32
    }
}

/// Start a continuous PC-speaker tone at `freq` Hz (0 stops it) without
/// waiting, so a game can play sound effects while it runs. Returns 0, or a
/// negative errno when there is no speaker.
pub fn sound_speaker(freq: u32) -> i32 {
    unsafe {
        syscall::syscall1(SYS_SOUND_SPEAKER, freq) as i32
    }
}

/// Query sound driver capabilities. Returns a bitmask of SOUND_CAP_* flags.
pub fn sound_get_caps() -> u32 {
    unsafe {
        syscall::syscall0(SYS_SOUND_GET_CAPS)
    }
}

// Sound capability flags (matching C module.h)
pub const SOUND_CAP_NONE: u32   = 0x00;
pub const SOUND_CAP_TONE: u32   = 0x01;
pub const SOUND_CAP_CHIME: u32  = 0x02;
pub const SOUND_CAP_SAMPLE: u32 = 0x04;
pub const SOUND_CAP_MUSIC: u32  = 0x08;
pub const SOUND_CAP_VOLUME: u32 = 0x10;
pub const SOUND_CAP_ALL: u32    = 0xFF;

// =========================================================================
// Graphics Display API
// =========================================================================

pub const GFX_MODE_TEXT: i32 = 0;
pub const GFX_MODE_640X480: i32 = 1; // Standard VGA mode 12h, 16 colors
pub const GFX_MODE_320X200: i32 = 2;
pub const GFX_MODE_640X480_VGA16: i32 = 1; // Backward-compatible alias

pub const GFX_PIXEL_TEXT16: u32 = 0;
pub const GFX_PIXEL_INDEX8: u32 = 1;
pub const GFX_PIXEL_VGA_PLANAR4: u32 = 2;

pub const GFX_BITMAP_INDEX8: u32 = 1;
pub const GFX_BITMAP_RGB332: u32 = 2;
pub const GFX_BITMAP_RGB24: u32 = 3;
pub const GFX_BITMAP_RGBA32: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct GfxInfo {
    pub width: u32,
    pub height: u32,
    pub pitch: u32,
    pub bits_per_pixel: u32,
    pub pixel_format: u32,
    pub framebuffer: *mut u8,
}

#[repr(C)]
struct GfxBitmap {
    width: u32,
    height: u32,
    stride: u32,
    format: u32,
    pixels: *const u8,
}

/// Set display mode (0 = text, 1 = VGA 640x480x16, 2 = VGA 320x200x256).
/// Mode 3 remains accepted by older kernels as an alias for VGA mode 1.
pub fn gfx_set_mode(mode: i32) -> i32 {
    unsafe { syscall::syscall1(SYS_GFX_MODE, mode as u32) as i32 }
}

/// Get current display mode
pub fn gfx_get_mode() -> i32 {
    unsafe { syscall::syscall1(SYS_GFX_MODE, 0xFFFFFFFF) as i32 }
}

/// Plot a pixel using the active display palette index.
pub fn gfx_put_pixel(x: i32, y: i32, color: u8) {
    unsafe { syscall::syscall3(SYS_GFX_PUTPIXEL, x as u32, y as u32, color as u32); }
}

/// Fill a rectangle at (x, y, w, h) with color
pub fn gfx_fill_rect(x: i16, y: i16, w: i16, h: i16, color: u8) {
    let arg1 = ((x as u32) << 16) | ((y as u16) as u32);
    let arg2 = ((w as u32) << 16) | ((h as u16) as u32);
    unsafe { syscall::syscall3(SYS_GFX_RECT, arg1, arg2, color as u32); }
}

/// Clear the graphics screen with color
pub fn gfx_clear(color: u8) {
    unsafe { syscall::syscall1(SYS_GFX_CLEAR, color as u32); }
}

/// Retrieve the active linear framebuffer pointer when the current mode provides one.
pub fn gfx_framebuffer() -> *mut u8 {
    unsafe { syscall::syscall0(SYS_GFX_FRAMEBUF) as *mut u8 }
}

/// Query the active display geometry and pixel layout.
pub fn gfx_get_info(info: &mut GfxInfo) -> i32 {
    unsafe { syscall::syscall1(SYS_GFX_INFO, info as *mut GfxInfo as u32) as i32 }
}

/// Draw a pitched INDEX8, RGB332, RGB24, or RGBA32 bitmap. INDEX8 pixels are
/// passed through in indexed modes; RGB formats are quantized to the active palette.
pub fn gfx_draw_bitmap(x: i16, y: i16, width: u32, height: u32,
                       stride: u32, format: u32, pixels: &[u8]) -> i32 {
    let bitmap = GfxBitmap {
        width,
        height,
        stride,
        format,
        pixels: pixels.as_ptr(),
    };
    let packed_xy = ((x as u16 as u32) << 16) | (y as u16 as u32);
    unsafe {
        syscall::syscall2(SYS_GFX_BITMAP, packed_xy, &bitmap as *const GfxBitmap as u32) as i32
    }
}

/// Replace palette entries in VGA mode 1 (16 colors) or mode 2 (256 colors).
pub fn gfx_set_palette(first: u16, entries: &[[u8; 3]]) -> i32 {
    if entries.is_empty() || first >= 256 || entries.len() > 256 - first as usize {
        return -1;
    }
    let packed = ((first as u32) << 16) | entries.len() as u32;
    unsafe {
        syscall::syscall2(SYS_GFX_PALETTE, packed, entries.as_ptr() as u32) as i32
    }
}

// =========================================================================
// Command-line Argument Parser
// =========================================================================
pub struct Args {
    argc: isize,
    argv: *const *const u8,
}

impl Args {
    pub unsafe fn from_raw(argc: isize, argv: *const *const u8) -> Self {
        Self { argc, argv }
    }

    pub fn len(&self) -> usize {
        if self.argc > 0 { self.argc as usize } else { 0 }
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    pub fn get(&self, index: usize) -> Option<&'static str> {
        if index >= self.len() || self.argv.is_null() {
            return None;
        }
        unsafe {
            let ptr = *self.argv.add(index);
            if ptr.is_null() {
                return None;
            }
            let mut len = 0;
            while *ptr.add(len) != 0 {
                len += 1;
            }
            let slice = core::slice::from_raw_parts(ptr, len);
            core::str::from_utf8(slice).ok()
        }
    }
}
