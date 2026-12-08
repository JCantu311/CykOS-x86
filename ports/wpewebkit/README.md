# WPE WebKit for CykOS

Goal: a modern web engine on CykOS. WPE WebKit was chosen over Chromium
because it builds with GCC and CMake, still supports 32-bit x86, needs no
Rust, and its JavaScript engine has a portable interpreter that works
without a JIT.

Source: `wpewebkit-2.54.4.tar.xz` from wpewebkit.org (sha256 in
`build.sh`), downloaded into `~/.cache/cykos-ports/dl` by `ports/lib.sh`.

## Status

| Stage | State |
|---|---|
| ICU 79.1 (`ports/icu`) | done; full data library (33 MB) |
| JavaScriptCore + `jsc` shell (`build.sh jsc`) | done; runs in CykOS |
| GLib, HarfBuzz, fontconfig, libxml2, SQLite and base graphics libraries | staged in `toolchain/ports-root/usr` |
| libpsl 0.21.5, nghttp2 1.65.0, OpenSSL 3.4.1 and libsoup 3.6.5 | built and staged |
| glib-networking OpenSSL module | built and staged as a loadable GIO module; CykOS GCC keeps static executables as its default and honors `-shared` |
| Mesa 24.3.4 softpipe, surfaceless EGL and GLES2 | built and staged; the QEMU EGL/GLES2 smoke test still faults during shared-library loading |
| libwpe 1.16.2 | static `libwpe.a` built against Mesa's shared `libEGL.so` |
| WebCore and WebKit | configure currently stops because libepoxy >= 1.5.4 is missing |
| CykOS WPE display backend | not started; must composite in software and present through `libcykwin` |
| Kernel signal delivery | basic handler, `SA_SIGINFO`, mask, sigsuspend and thread-directed tests passed; the exact nested WTF suspend/resume regression still needs a fresh QEMU run |
| GLib event loop | GLib 2.84.0 configures `poll`; `HAVE_EPOLL_CREATE` and `HAVE_EVENTFD` are absent, so these syscalls are not currently required |

`jsc` runs `tests/jstest.js` with 0 failures. The test covers classes,
generators, BigInt, Unicode regular expressions, Intl (number, date,
collation, segmentation through ICU), WeakRef, typed arrays, ES2023
methods and async ordering. The interpreter runs about 12 million simple
loop iterations per second under KVM.

## Building

    make cross-toolchain              # once
    ports/icu/build.sh
    ports/wpewebkit/build.sh jsc
    ports/wpewebkit/build.sh webkit   # after libwpe and CykOS EGL are staged
    make                              # the image gets /usr/bin/jsc

Then, in CykOS: `jsc file.js` or `jsc -e 'print(1+1)'`.

## How JavaScriptCore is configured

- The `JSCOnly` port is used, with a static `libJavaScriptCore.a` and the
  generic event loop.
- WebKit's defaults for 32-bit x86 apply: the C loop interpreter (no JIT,
  no WebAssembly, no sampling profiler) and the system allocator.
- The code is built with frame pointers, so with `CYKOS_BACKTRACE=1` an
  `abort()` prints return addresses. On the build machine,
  `i686-cykos-addr2line -f -C -e ~/.cache/cykos-ports/build/jsc-build/bin/jsc ADDR...`
  turns them into function names.

## Patches (`patches/`)

- `0001`: libpas keeps its pointer pair in a 64-bit integer when the
  compiler has no 128-bit type (GCC on 32-bit x86). Upstream only covers
  Clang and 32-bit ARM there.
- `0002`: `OS(CYKOS)` in WTF. CykOS gets the memory status used by
  Linux and FreeBSD, read through `sysinfo()`. CykOS reports system-wide
  memory in use, not per-process use.

To work on WebKit itself, keep a git copy of the tree (`git init` and
commit the unpacked release), edit it, and save `git diff` as patches here.

## What CykOS gained along the way

These are general improvements, not tailored to WebKit:
- **Kernel:**
  - `mprotect` (syscall 125, as on Linux i386) and `madvise` (219);
  - `SYS_MEMINFO` (243);
  - `/dev/random` and `/dev/urandom`;
  - linker-script headers: `__ehdr_start`, a read/execute text segment
    and a read/write data segment.
- **libc:**
  - memory: `mprotect`, `madvise`, `posix_madvise`, `mincore`, `msync`
    and `mlock`; `mmap` now honours `prot`;
  - system information: `sysinfo()` and `_SC_PHYS_PAGES`;
  - program headers: `<elf.h>`, `<link.h>`, `dl_iterate_phdr` and
    `dladdr`;
  - kernel-backed signals: `<sys/ucontext.h>`, `siginfo_t`, `sa_sigaction`,
    masks, `sigsuspend` and `pthread_kill`, including WTF's nested
    suspend/resume pattern on a blocked worker; `SA_RESTART` behavior,
    alternate stacks, synchronous fault signals and floating-point context
    save/restore are not implemented;
  - `<fenv.h>`.
- **Build:** the ports infrastructure (`ports/lib.sh`,
  `toolchain/cykos.cmake` and `toolchain/ports-root`).

## Next steps

1. **Resolve EGL runtime loading:** make `EGLTEST.BIN` complete its
   surfaceless GLES2 clear/readback under a 4 GiB QEMU guest. It currently
   reaches a kernel page fault at EIP `0x00400037` while loading shared
   libraries; the new high-address DSO arena has not resolved this yet.
2. **Finish WebKit dependencies:** port libepoxy >= 1.5.4, then retry
   `ports/wpewebkit/build.sh webkit` and fix subsequent target-OS configure,
   compile and link blockers.
3. **Rendering:** implement a CykOS WPE platform that composites in software
   and presents frames through `libcykwin`; no GPU driver is available.
4. **Regression and roadmap:** run SYSTEST, THREADTEST (including the nested
   WTF signal case), CXXTHR, CXXTEST, `jsc tests/jstest.js`, native `g++`,
   HTTPS `git clone`, and the WPE binary in headless QEMU. Also verify the
   BIOS/UEFI kernel map limits, zero XMM instructions and no 64-bit division.
   SYSTEST currently has one unrelated C99/libm failure; mark each result
   here only after rerunning it against the current image.
