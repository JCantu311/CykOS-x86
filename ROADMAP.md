# CykOS-x86 roadmap

This file tracks what CykOS-x86 can do, what is planned and how to work on
it, so that anyone picking the work up (people or agents) can see where
things stand. How finished features work is described in `README.md` and the
per-directory READMEs (`ports/README.md`, `ports/wpewebkit/README.md`,
`toolchain/README.md`, `desktop/README.md`, `src/storage/README.md`), not
here.

CykOS-x86 is the modern member of the CykOS family. Its sibling CykOS-65 runs
on the Cykomputer, a W65C02-based home computer, and stays deliberately
one-bit; CykOS-x86 has no drawing limits. Keep it recognisably a family
member: the logo, the yellow-red-blue band and the Spleen font (see
`desktop/README.md`, "Design").

Keep this file current: move an item to **Implemented** only once it is
verified (in QEMU, with `tools/check.sh` passing), and update the plans when
they change.

## Implemented

- **Boot:** BIOS (FAT16 loader) and UEFI (GRUB, Multiboot2); an installer ISO
  with a live session.
- **Memory:** PAE paging. CykOS uses up to 64 GiB of RAM, and each process
  has about 3 GiB of address space. Pages can be no-execute (see
  [Memory](README.md#memory)).
- **Processes:** preemptive scheduling of a task table sized from RAM; `fork`,
  `execve`, `waitpid` and pipes; kernel threads behind pthreads and futexes;
  user signal delivery (`sigaction`, `siginfo_t`, masks, `sigsuspend` and
  `pthread_kill`, including the nested SIGUSR1 suspend/resume pattern WTF uses;
  tested in QEMU, with some POSIX semantics still incomplete);
  `mmap`, `mprotect` and `madvise`; a file cache through which processes
  share the read-only pages of shared libraries (WebKit's 125 MB library)
  and of read-only file mappings (ICU's data); shared memory; Unix sockets with
  descriptor passing; pseudo-terminals; `eventfd` and `epoll`.
- **Storage:** IDE, AHCI, NVMe and USB mass storage; FAT16, FAT32 and an
  ext2 root (files up to 4 GiB, through triple-indirect blocks); paths up to
  511 bytes (`VFS_PATH_MAX`); `statvfs` reports real free space.
- **Networking:** e1000, DHCP, TCP/IP sockets and DNS; HTTPS through
  wolfSSL (curl, git).
- **Input and output:** PS/2 and USB keyboards, a mouse, the Bochs/QEMU
  display and UEFI framebuffers, PC speaker sound.
- **Power:** `shutdown` and `reboot` (commands, the desktop's Home menu
  and `reboot(2)`) sync the disks and power off or restart through ACPI
  (the `_S5_` sleep state and the FADT reset register), falling back to the
  keyboard controller and the emulators' power-off ports.
- **Desktop:** a window server (`cykws`), the `cykui` toolkit, a terminal,
  file manager, text editor, image viewer, settings, Doom, chess against a
  bot, the Cykis falling-blocks game, and the Links
  and NetSurf browsers, in CykDE, a colour look that keeps the family
  marks of CykOS-65 (the logo, its yellow-red-blue band and the Spleen
  font): a bar of tabs along the top with a Home start menu (with folders
  built from each program's metadata), and windows with rounded corners,
  soft shadows and modern window buttons.
- **Toolchains:** a GCC 16.2 cross compiler (`make cross-toolchain`) and a
  native GCC 16.2 with binutils 2.45 and libstdc++ (`make native-toolchain`),
  plus the older bundled GCC 4.6.4. The native g++ also builds shared
  libraries and programs that use them (`-specs=cykos-dynamic.specs`),
  including C++ exceptions thrown across them.
- **Ports:** make, git 2.56.1 with HTTPS, ICU 79.1, and WPE WebKit 2.54.4:
  the `jsc` shell and `cykbrowse`, a browser window on cykws with tabs, a
  toolbar (back, forward, reload, address field), find in page, zoom,
  bookmarks and history, text selection, the desktop clipboard and
  downloads; Wikipedia and GitHub pages render fully. WebKit paints
  pages on the CPU through a CykOS WPE platform (`libcykwin`), with HTML,
  CSS and JavaScript working, and HTTPS pages load with certificate
  checks (libsoup over glib-networking's OpenSSL backend); its web and
  network processes are separate programs, as on Linux. Mesa 24.3.4
  softpipe provides surfaceless EGL and OpenGL ES (`EGLTEST.BIN` clears and
  reads back a framebuffer), loaded as shared libraries with `dlopen`. The
  X Window System: the X.Org 21.1 server as `Xcykws`, whose screen is a
  cykws window, with the X client libraries, twm and the classic X programs
  (see [X11](README.md#x11)). FFmpeg 9.1: `ffmpeg`, `ffprobe` and the
  libraries, with x86 assembly up to SSE4.2, decoding H.264 and VP9 bit for
  bit as on Linux, and `cykplay`, a video and sound player window
  (`tests/qemu/test_ffmpeg.py`). See `ports/README.md` for the full list.

Known limits are listed in `README.md` under
[Hardware limitations](README.md#hardware-limitations) and
[Memory](README.md#memory).

## Planned, roughly in order

1. **Web media:** finish `<video>`/`<audio>` in WebKit. GStreamer 1.28.10 is
   ported and WebKit is built with video and Media Source; playback of
   local files and sound are not verified yet. Then document the GStreamer
   port (a `ports/gstreamer` README) and update "How WebKit is configured"
   in `ports/wpewebkit/README.md`, which still says media is off.
2. **Web engine:** speed (the C loop interpreter, CPU painting). WebKit is
   one shared library (125 MB, with ICU's data in a separate 33 MB file),
   and its read-only pages are shared between processes since 2026-12-10.
   See `ports/wpewebkit/README.md`.
3. **Kernel features the engine needs:** remaining signal semantics only if
   WebKit requires them (`SA_RESTART`, alternate signal stacks and
   synchronous fault-to-signal delivery); writable `MAP_SHARED` file
   mappings (WebKit's HTTP disk cache uses them for blobs, see below).
4. **Memory:** copy-on-write `fork` and pages allocated on first touch (today
   both copy or allocate every page at once); more kernel heap than the
   current 4 MiB.
5. **Repository clean-up**, in small, reviewable steps, rebuilding and running
   the regressions after each:
   - split the rest of `syscall_dispatch` (file I/O, the console and
     keyboard calls, ioctl, fcntl, listdir): these share many static helpers
     with the descriptor table, so move the descriptor table into its own
     file first;
   - look for more dead code and stale comments;
   - make naming and comment style consistent.

   Done so far: generated trees untracked; the ELF loader, signals, sound,
   display, process and memory calls split out of `usercmd.c`/`syscall.c`
   (each area through a `syscall_<area>_call` declared in
   `syscall_internal.h`); the README split into per-directory READMEs.
6. **libc++:** add LLVM's libc++ (with libc++abi) as a second C++ standard
   library next to libstdc++, which GCC 16 already provides for `i686-cykos`
   with the posix thread model. Some software (Clang/LLVM, Chromium-based
   browsers) expects it, and it is a prerequisite for porting Clang.
   - Build it for the cross toolchain from the LLVM runtimes (`libcxx`,
     `libcxxabi`, optionally `libunwind`) with `toolchain/cykos.cmake`; check
     which compiler versions that LLVM release supports.
   - Select it with `-stdlib=libc++` (Clang) or `-nostdinc++` plus include
     and library paths (GCC); keep libstdc++ the default.
   - From libc it needs pthreads, `<wchar.h>`/`<wctype.h>`/`<uchar.h>`,
     `<fenv.h>` and POSIX locale objects (all done), and likely more locale
     coverage (`strtod_l`, `isalpha_l` and the like), `aligned_alloc`/
     `posix_memalign` and `__cxa_thread_atexit`-style thread-local
     destructors. Add what is missing generally, not just for libc++.
   - Verify with `CXXTEST` and `CXXTHR` rebuilt against it, plus a
     libc++-only test (ranges, `<format>`, `<thread>`, `<filesystem>`,
     exceptions across threads).
7. **Qt:** Qt 5.15 (or 6) with a platform plugin that draws through `cykws`,
   or through X11. `eventfd`/`epoll`, fontconfig and FreeType are available;
   D-Bus can be left out.
8. **XFCE:** on top of X11 and GTK. GLib is ported; it also needs Cairo,
   Pango, GTK and a window manager (xfwm4 or a lighter one).
9. **Multicore (SMP):** design new kernel code with it in mind now (see the
   scalability rule below). Work needed:
   - detect CPUs (ACPI MADT, or the MP tables as a fallback) and set up the
     local APIC and IOAPIC, replacing the legacy PIC/PIT paths where needed;
   - start the application processors from a real-mode trampoline (in low
     memory, below the 32 MiB identity map) and give each CPU its own
     GDT/TSS, kernel stack, idle task and per-CPU data;
   - a per-CPU scheduler: run queues, load balancing and thread/CPU
     affinity, keeping the 10 ms time slice per CPU;
   - kernel locking: spinlocks for the heap, the page allocator and page
     tables, the scheduler, the VFS and block cache, sockets and pipes, the
     input queues, the record-lock table (`filelock.c`), the shared offset
     records, the file cache (`filecache.c`) and the write-back state in
     `vfs.c`. Today the kernel assumes one CPU and relies on interrupts
     being off (syscalls run with IF=0);
   - TLB shootdowns by inter-processor interrupt when a mapping changes in
     an address space other CPUs use (`paging_protect_user_range`,
     `paging_free_user_range`, `paging_revoke_device`);
   - per-CPU FPU/SSE context, and futexes and thread APIs safe across CPUs;
   - the real CPU count from `get_nprocs()`/`sysconf(_SC_NPROCESSORS_ONLN)`;
   - test with QEMU `-smp 2` and `-smp 4`, the regressions, and new stress
     tests for races (threads, fork, pipes, file I/O).
10. **x86_64:** a 64-bit kernel and userland after the browser work. The PAE
    page tables already use the long-mode entry format.

## Open issues and follow-ups

- **Browser:**
  - WebKit's HTTP disk cache (`~/.cache/cykbrowse/WebKitCache`) stores
    nothing: only `salt` and an empty `Blobs` folder appear. Free space is
    reported correctly since `statvfs` was implemented (2026-12-11); blobs use
    writable `MAP_SHARED` file mappings, which CykOS refuses with ENODEV, but
    the records folder is never created either, so the cause is still
    unknown. The Cache API store (`CacheStorage`) works.
  - memory use with several heavy pages; speed (the C loop interpreter, CPU
    painting);
  - a download list or notification; images on the clipboard; more windows;
    address-field completion from history; editing bookmarks; session
    restore;
  - a pixel check on `tests/qemu/test_cykbrowse.py`'s `--shots` screendumps
    (it checks log lines only).
- **X11:** xterm (needs bitmap fonts or a font path; the server has only
  `fixed` and `cursor`); a menu entry that starts the server and a window
  manager; MIT-SHM over cykws shared memory; rootless X windows as cykws
  windows.
- **cykplay:** subtitles, a seek bar and controls in the CykDE theme (its
  paused/ended boxes are still one-bit), a playlist, choosing the audio
  track. `/dev/tty` and `/dev/stdout` paths are missing (the console has no
  device file; `dup` of the console stdio works).
- **Desktop:**
  - not yet in the CykDE colour theme: cykplay's paused/ended boxes, Links,
    NetSurf's own frontend chrome and X11; a dark variant could be offered
    in Settings;
  - the Home menu has no scrolling, so a folder with very many programs could
    run past the bottom of the screen; Files could use the same program
    metadata for "open with" (cykplay declares `needs=file`);
  - a menu bar widget in cykui; a tray protocol for program icons; window
    icons; key repeat on scroll-bar arrows.
- **Power:** suspend (ACPI S3) and a power button event (needs an ACPI
  interpreter for the GPE/SCI path); the Home menu's Restart/Shut Down wait 8
  seconds for programs that ignore CLOSE before asking.
- **Chess:** an opening book; the promotion chooser is tested only on the
  host.
- **Signals:** `msleep`/`nanosleep` are not cut short by a signal (the
  handler runs when the sleep ends); `alarm()` is a stub; a forked child's
  `kill(getppid(), ...)` may not reach a foreground parent, because
  `SYS_KILL` matches scheduler pids and the foreground program's
  user-visible pid differs (unverified).

## Possible work (suggestions)

- **Per-process identity:** there is one system-wide uid (`permissions.c`),
  not one per process, so `setuid` in a program changes the whole session.
  Make it per process before any multi-user or sandboxing work (WebKit's web
  process would want it).
- **Virtual-machine drivers:** virtio-blk, virtio-net and a virtio-gpu or
  simple framebuffer path would make QEMU faster; more NICs (RTL8139/8169)
  and IPv6.
- **Real hardware:** everything so far was tested in QEMU. Try real machines
  (BIOS and UEFI) and add drivers as needed (USB hubs and hot-plug, non-boot
  HID, UAS, HDA playback are unimplemented).
- **Storage:** GPT, ext2 journaling or ext4 read support, and an `fsck`.
- **Shared libraries:** libc and libstdc++ are still static in each
  high-address program; sharing them would make every program smaller, but
  needs care with libc's start-up and TLS.
- **Job control in the shells:** neither CykShell nor `/bin/sh` supports
  `&`/`fg`/`bg` interactively, which makes multi-process tests awkward.
- **Package or build flow:** `make` builds the whole image; installing a
  ported package into a running system (or rebuilding only the ports) would
  speed iteration.

## Working rules

- Design every feature for scalability: no new hard-coded small limits
  (fixed-size tables, 64-task or 64-descriptor style caps, fixed buffers)
  where a growable structure or a limit derived from available memory would
  do; keep memory and time costs bounded as the number of processes, files,
  devices, CPUs and the amount of RAM grow; don't tie new code to a single
  CPU, a single device or one program. Where a fixed limit is unavoidable,
  name it in one place and document it in `README.md`.
- Improve libc in general ways; never tailor it to one program. Terminal
  behaviour belongs in the shell and kernel.
- CPU features: SSE is allowed; AVX is not (the minimum CPU is SSE2, and
  `boot.s`/`uefi_entry.asm` halt without it). Kernel code is built with
  `-mno-sse` and the kernel does not save SSE state on task switches, so
  kernel code that uses SSE must save and restore that state first.
  `objdump -d bin/KERNEL.ELF | grep -c xmm` must stay 0.
- Kernel size: the BIOS image must end at or below 0x90000 and the UEFI image
  at or below 0x180000 (`tools/check.sh` checks both). Raising either means
  changing stage2/the real-mode loader (BIOS) or the linker script and
  `uefi_entry.asm` (UEFI) and testing both boot paths.
- The kernel has no libgcc, so no 64-bit division in it. Apps linked straight
  with `ld` (the Makefile's C apps) have no libgcc either, so libc must not
  need it.
- Ports use `ports/lib.sh` and install into `toolchain/ports-root/usr`. Build
  them with the GCC 16 cross toolchain (`make cross-toolchain`); use
  `toolchain/cykos.cmake` for CMake projects. Conventions are in
  `ports/README.md`; `ports/build-all.sh` builds every port in order.
- Test in QEMU with `tests/qemu/cykvm.py`. After changes to the kernel or
  libc run `tools/check.sh`, which builds (under the RAM cap), checks the
  kernel size rules and runs the regressions in
  `tests/qemu/run_regressions.py`, then `tests/qemu/test_power.py` and
  `tests/qemu/test_ffmpeg.py` (`--no-build` and `--no-test` skip halves).
- Builds stay under 8 GB of RAM: run them as
  `systemd-run --user --scope -p MemoryMax=8G -p MemorySwapMax=0 ...`, WebKit
  with `JOBS=3`, detached (`setsid nohup ... &`) so they survive the session.
  Don't run QEMU tests during a build.
- Agents: commit only when asked.

## Gotchas

- **Paths:** the ext2 root is case-insensitive and case-preserving, and
  `makeext2.py` upper-cases every image path. Kernel paths are capped at
  `VFS_PATH_MAX` (512 with the terminator, `src/storage/vfs.h`; libc
  `PATH_MAX` matches; raised from 128 on 2026-12-11 because WebKit
  CacheStorage paths are ~220 bytes). User paths up to twice that are
  accepted when they normalize below it. `debugfs` writes into a test image
  need upper-case paths, e.g. `/HOME/USER/X`; files the guest creates keep
  the case they were given (`/var/log/cb.log` is `/VAR/LOG/cb.log` to
  debugfs).
- **Guest `/tmp`** is on the disk (`/TMP`): `tests/qemu/test_ffmpeg.py` reads
  files the guest wrote there back with debugfs, as `TMP/name` with the name
  in the case the guest used.
- **Syscall numbers:** new ones use the Linux i386 number when it is free.
  220 and up overlap the socket calls, so check
  `libc/include/cykos/syscall.h`. `tests/test_syscall_abi.py` checks the Rust
  copies against it.
- **Linking:** `toolchain/cykos-high.ld` must keep its `.tdata`/`.tbss` rules
  (libstdc++ uses `.tbss.*`); an empty `PT_TLS` or `PT_DYNAMIC` is ignored by
  the kernel. Dynamic links: name libraries as files between
  `-Wl,-Bdynamic` and `-Wl,-Bstatic` (a leading `-Bstatic`, or gcc's default
  `-static`, makes ld refuse any `.so`); build libraries with
  `-specs=cykos-dynamic.specs -shared -nostdlib++` so libstdc++ stays in the
  program (libstdc++.a is not PIC: its `call_once` TLS would need
  initial-exec relocations against the library). `readelf -d` of a static
  program prints "no .dynamic section in the dynamic segment"; that is
  harmless. High-address programs load at `0x04000000`, may be up to 256 MB
  on disk and must end below `0x30000000`; main stack and TLS sit at
  `0x5EFF0000`-`0x5F100000` and libc's `pthread.c` hard-codes them.
- **GCC patch:** regenerate `toolchain/patches/gcc-16.2.0-cykos.patch` by
  diffing only `a/gcc` against `b/gcc` with the `gcc/` prefix stripped, and
  check each hunk lands in the `*-*-cykos*` section of `config.gcc`.
- **WebKit patches:** `ports/lib.sh` re-extracts a source tree (and the
  WebKit build then starts over, which takes hours) whenever the archive or a
  patch changes. To change WebKit, edit the unpacked tree in
  `~/.cache/cykos-ports/build/wpewebkit-2.54.4`, regenerate the patch from
  copies of the pristine and edited files, check that the patches reproduce
  the tree, and write the new stamp by hand:
  `cat ~/.cache/cykos-ports/dl/wpewebkit-2.54.4.tar.xz ports/wpewebkit/patches/*.patch | sha256sum | cut -d' ' -f1 | tr -d '\n' > ~/.cache/cykos-ports/build/.wpewebkit-2.54.4.src`.
- **Relinking after libc changes:** the shared WebKit holds no libc, so
  `ports/wpewebkit/build.sh shared` (7 seconds) relinks WebKit's programs
  with the new libc. `jsc` is still static: delete
  `~/.cache/cykos-ports/build/jsc-build/bin/jsc` before `build.sh jsc`.
  Rebuild the sysroot (`toolchain/build-cross-toolchain.sh sysroot`) and the
  shared libc (`bash ports/libc/build.sh`; it is not executable) after
  `make bin/libc.a`. GLib bakes some libc constants in (`SOMAXCONN`), so
  header changes may need `ports/glib/build.sh` too. The sysroot step copies
  only headers whose contents changed and keeps their source time stamps
  (`cp -p`); a header copied with a new time stamp makes ninja recompile all
  of WebKit (hours). Check with
  `ninja -C ~/.cache/cykos-ports/build/webkit-build -n | grep -c Building`
  before a WebKit build, and `ninja -d explain -n` to see why.
- **libc header changes without rebuilding WebKit:** after an additive libc
  header change (new declarations only), give the staged sysroot copies of
  the changed headers back their old time stamps
  (`touch -d "2026-12-09 01:20:19" FILE`) so the WebKit ninja build does not
  start over; check with `ninja -n | grep -c Building` as above.
- **Installing a port touches its headers:** reinstalling a library WebKit
  uses (ICU on 2026-12-10) gives its headers new time stamps and ninja then
  recompiles most of WebKit. Before a WebKit build after such an install,
  backdate the unchanged headers
  (`find toolchain/ports-root/usr/include/unicode -type f -exec touch -d "2026-12-09 01:00:00" {} +`)
  and check `ninja -n | grep -c Building`; an interrupted build may already
  have rebuilt a precompiled header, after which its dependents must follow.
- **Running scripts:** never edit a bash script while it runs (bash reads it
  as it goes); stage the new version and copy it in afterwards.
- **Debugging aborts:** run with `CYKOS_BACKTRACE=1` (libc `abort()` prints
  frame-pointer addresses), then
  `i686-cykos-addr2line -f -C -e <unstripped binary>` (WebKit's unstripped
  programs are in `~/.cache/cykos-ports/build/webkit-build/bin`). Exit status
  134 means abort. A process killed by a fault prints
  `Process N stopped after CPU exception` with EIP and CR2 on the console. To
  find a failing libc call, relink with `-Wl,--wrap=NAME` and a wrapper that
  logs arguments and errno.
- **Memory:** kernel `malloc` is freed when the foreground program exits;
  anything long-lived or shared uses `kmalloc`. The kernel heap is 4 MiB, so
  `$(...)` capture in CykShell is capped at 64 KiB. Page-table and ordinary
  shared-memory frames must come from the low 768 MiB (the kernel reaches
  them directly); file-cache objects use user frames by page number and are
  reached only through mappings. User pages cannot be mapped below 32 MiB
  (`LOW_LIMIT`, the identity map), so shared pages of ordinary low-address
  apps go in their shared-memory window (`usercmd_place_shared`); their own
  mmap area is in low memory. libc silently falls back to a private copy
  when a read-only file mapping fails, so test that a mapping is sealed, not
  just its contents.
- **Task slots:** the task table (`SCHED_TASKS_*` in `sched.h`) is sized from
  RAM at boot and holds every thread; WebKit needs well over 64. The table,
  per-slot tables in `usercmd.c`/`syscall.c` (`sched_task_capacity()`) and
  16 KiB kernel stacks come from `paging_alloc_kernel_pages` (contiguous
  lowmem frames in the 0xC0000000 window, not identity-mapped: a kernel-stack
  buffer cannot be DMA'd, ATA already falls back to PIO). Loops over tasks
  stop at `g_task_high`.
- **Image file names:** makeext2.py upper-cases every path, except the file
  names (not directories) under `usr/etc`, `usr/share/mime` and
  `usr/share/X11`, which keep their case (`CASE_PRESERVING_DATA`):
  fontconfig, for one, loads only `*.conf` from `conf.d`. Add a directory
  there when a port's data is matched by name. The image also depends on the
  ports' libexec programs, shared libraries and data (`PORT_IMAGE_FILES` in
  the Makefile), so `make` notices a change to them; a dangling symlink in
  `toolchain/ports-root/usr/lib` stops make.
- **X server debugging:** xtrans prints only level-1 errors (`XTRANSDEBUG`),
  and a transport flagged disabled fails silently. A fault prints EIP on the
  console: symbolise it with
  `addr2line -f -e ~/.cache/cykos-ports/build/xorg-server-21.1.26-cykos/hw/cykws/Xcykws`
  (the installed copy is stripped). The X server's meson is
  `~/.cache/cykos-ports/meson-venv/bin/meson`.
- **QEMU testing:**
  - Typed command lines echo, so wait for output text or a regex, not for a
    string the command itself contains.
  - Sleep about 1.5 s between typed commands.
  - Do not run several test scripts that write into images in parallel; they
    share temporary partition files.
  - Do not wait for a process with `pgrep -f PATTERN` when the pattern also
    appears in your own command line; it matches itself and never ends.
  - Delete the per-VM disk copies after runs (each is a 1 GiB copy of the
    image); check for orphaned `qemu-system-i386` processes from earlier
    runs too.
  - Never run `make` while `test_cykbrowse.py` or `run_regressions.py` is
    running: it replaces the image the tests copy.
  - GUI programs: start `cykws -t SECONDS -e PROGRAM` from the shell and take
    `screendump FILE.ppm` from the QEMU monitor.
  - Mouse input through the monitor: a positive `mouse_move` dz turns the
    wheel up, and QEMU's PS/2 mouse keeps what it could not send of a long
    move and adds it to the next one, so move in steps of a few hundred
    pixels (see `test_cykbrowse.py`).
  - Before reading files back with debugfs, give the guest about 5 seconds at
    the prompt (periodic write-back) or type `sync`; quitting QEMU right away
    can lose recent writes.
- **Shell safety:** never `rm` a variable path unguarded; use literal paths
  or `"${P:?}"`.
