# CykOS-x86

![CykOS](data/branding/cykos-logo.png)

The Beginning of my Operating System Development

CykOS-x86 is a 32-bit Intel OS closely related to CykOS-65, used on the
Cykomputer, a W65C02-based home computer. The logo's sources are in
`data/branding`: `make_logo.py` draws it from one description and writes the
SVG, the PNGs, the copies the desktop draws (`gfx_draw_cykos_logo_colour`, and
the one-bit `gfx_draw_cykos_logo` of the CykOS-65 look) and
the text-mode banner the kernel and the BIOS installer print.

## Roadmap

This list tracks what CykOS can do and what is planned, so that anyone
working on it (people or agents) can see where things stand. Update it when
a milestone is finished or a plan changes. Details are in the sections below
and in `ports/README.md`, `ports/wpewebkit/README.md` and `toolchain/README.md`.

**Implemented**
- **Boot:** BIOS (FAT16 loader) and UEFI (GRUB, Multiboot2); an installer ISO
  with a live session.
- **Memory:** PAE paging. CykOS uses up to 64 GiB of RAM, and each process
  has about 3 GiB of address space. Pages can be no-execute (see
  [Memory](#memory)).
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
  ext2 root (files up to 4 GiB, through triple-indirect blocks).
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
  font): a bar of tabs along the top with a Home start menu, and windows
  with rounded corners, soft shadows and modern window buttons.
- **Toolchains:** a GCC 16.2 cross compiler (`make cross-toolchain`) and a
  native GCC 16.2 with binutils 2.45 and libstdc++ (`make native-toolchain`),
  plus the older bundled GCC 4.6.4. The native g++ also builds shared
  libraries and programs that use them (`-specs=cykos-dynamic.specs`),
  including C++ exceptions thrown across them.
- **Ports:** make, git 2.56.1 with HTTPS, ICU 79.1, and WPE WebKit 2.54.4:
  the `jsc` shell and `cykbrowse`, a browser window on cykws with tabs, a
  toolbar (back, forward, reload, address field), find in page, zoom,
  bookmarks and history, text selection, the desktop clipboard and
  downloads; Wikipedia and GitHub pages render
  fully. WebKit paints
  pages on the CPU through a CykOS WPE platform (`libcykwin`), with HTML,
  CSS and JavaScript working, and HTTPS pages load with certificate
  checks (libsoup over glib-networking's OpenSSL backend); its web and
  network processes are separate programs, as on Linux. Mesa 24.3.4 softpipe provides surfaceless EGL and
  OpenGL ES (`EGLTEST.BIN` clears and reads back a framebuffer), loaded as
  shared libraries with `dlopen`. The X Window System: the X.Org 21.1
  server as `Xcykws`, whose screen is a cykws window, with the X client
  libraries, twm and the classic X programs (see [X11](#x11)). FFmpeg 9.1:
  `ffmpeg`, `ffprobe` and the libraries, with x86 assembly up to SSE4.2,
  decoding H.264 and VP9 bit for bit as on Linux, and `cykplay`, a video and
  sound player window (`tests/qemu/test_ffmpeg.py`). See
  `ports/README.md` for the full list.

**Planned, roughly in order**
1. **Web engine:** speed (the C loop interpreter, CPU painting). WebKit is
   one shared library (125 MB, with ICU's data in a separate 33 MB file),
   and its read-only pages are shared between processes since 2026-12-10.
   See `ports/wpewebkit/README.md`.
2. **Kernel features the engine needs:** remaining signal semantics only if
   WebKit requires them (`SA_RESTART`, alternate signal stacks and
   synchronous fault-to-signal delivery).
3. **Memory:** copy-on-write `fork` and pages allocated on first touch (today
   both copy or allocate every page at once); more kernel heap than the
   current 4 MiB.
4. **x86_64:** a 64-bit kernel and userland after the browser work. The PAE
   page tables already use the long-mode entry format.

Known limits are listed under [Hardware Limitations](#hardware-limitations)
and [Memory](#memory).

## Testing

- **Host checks:** `python3 -m unittest discover -s tests` checks the image
  layout and that the C and Rust syscall numbers agree.
- **In QEMU:** `python3 tests/qemu/run_regressions.py` boots a copy of
  `bin/images/cykos.img` and runs the in-guest regression programs (SYSTEST,
  THREADTEST, CXXTEST, CXXTHR, DYNTEST, the pty, shared-memory, socket,
  window-server, graphics and EGL tests, `jsc` and native `g++`); `--net` adds an HTTPS `git clone`, and
  `--list` shows them. `tests/qemu/test_ext2_large.py` checks files past the
  ext2 triple-indirect boundary, and `tests/qemu/test_x11.py` runs the X
  server with twm, xeyes, xclock and xev and checks keyboard and mouse
  input. `tests/qemu/test_power.py` restarts and powers off from the shell
  and checks that files written just before are on the disk;
  `tests/qemu/test_ffmpeg.py` compares FFmpeg's decoding in CykOS with the
  build machine's. `tests/qemu/cykvm.py` is the QEMU driver
  these use (type with `sendkey`, read the text screen, add files to the
  image copy with debugfs); see its docstring.
- **All at once:** `tools/check.sh` runs `make` (under an 8 GB memory cap when
  `systemd-run` is available), checks the kernel rules the compiler does not
  (image ends at 0x90000 and 0x180000, no xmm registers, no 64-bit division)
  and runs `run_regressions.py`, then (for the whole set) `test_power.py` and,
  once FFmpeg is built, `test_ffmpeg.py`; `--no-build`, `--no-test`, and
  arguments after `--` go to the regression runner.
- **Manual steps:** `SMOKE_TESTS.md`.

## Build and run

Build the bootable raw disk and, when conversion tools are installed, virtual disk images:

```sh
make
```

The Makefile is the single build definition; `make.sh` is a thin wrapper that
runs `make clean` followed by a parallel `make`. C objects record their header
dependencies, so editing a header rebuilds everything that includes it. Use
`make rebuild` for a clean rebuild; use `make toolchain` to build and stage the bundled native GCC
and Binutils tools explicitly. Ordinary `make` builds the toolchain only when
its inputs are newer than the staged compiler or the compiler is missing.

The build places images under `bin/images`: `os_image.bin` and `cykos.img` are raw images; VDI, VMDK, and VHD are generated when `VBoxManage` or `qemu-img` is installed. BIOS boots `KERNEL.BIN` through the FAT16 loader. UEFI boots `EFI/BOOT/BOOTX64.EFI`, which starts the Multiboot2 ELF kernel. The kernel probes native AHCI SATA, NVMe namespace 1, then legacy IDE for its root disk; IDE disks use bus-master DMA when the PCI IDE controller supports it, otherwise PIO with READ/WRITE MULTIPLE.

The bundled native GCC/Binutils toolchain is reused for normal builds. Rebuild
it explicitly with `make toolchain` or `CYKOS_BUILD_TOOLCHAIN=1 make rebuild`.
When libc changes, image builds refresh the toolchain runtime binaries so that
the bundled `gcc`, `cc1`, assembler, and linker use the current CykOS runtime.
The first toolchain build takes substantially longer because it builds GCC and
Binutils from source; a libc-only refresh reuses the configured build tree.

The bundled `gcc` targets 32-bit i386 CykOS ELF executables. For example, on a
booted image:

```sh
gcc -fsyntax-only hello.c
gcc hello.c -o hello
```

`-E` preprocesses only, `-S` emits assembly, and `-c` compiles to an object
without linking. The bundled compiler has a 32-bit address space and its memory
use is limited by the memory available to the running CykOS VM. See
[`toolchain/README.md`](toolchain/README.md) for host-side build details.

When `xorriso` is installed, `make` also creates
`bin/images/cykos-installer.iso` with BIOS and UEFI El Torito entries. In
BIOS/Legacy mode the menu offers a CykOS live session or disk installation. In
UEFI mode GRUB starts the live kernel and passes the bundled disk image as a
Multiboot module; the live session mounts its ext2 root. With enough contiguous
RAM it copies the image to a RAM disk, so filesystem changes work during the
session and disappear at shutdown. The UEFI entry currently boots the live
session; the destructive disk-install menu is BIOS-only.

The BIOS install option lists BIOS hard disks, excludes the BIOS boot medium, and
requires selecting a disk plus typing `ERASE` before writing. It replaces the
selected disk's partition table and writes the bundled image from sector 0;
sectors beyond the image on a larger disk are left unchanged. The target must
be at least as large as the image and expose 512-byte sectors through BIOS
EDD. The installer ISO builder verifies that its embedded disk image and BIOS
kernel match the source files. UEFI boot files require `grub-mkstandalone`,
GRUB EFI modules, and mtools (`mformat`, `mmd`, and `mcopy`).
If the ISO is not generated, install `xorriso` and rebuild.

## Disk image utility

`tools/cykos-disk.py` provides host-side operations for the current BIOS image
layout. After building CykOS, create an image with
`python3 tools/cykos-disk.py format-image /path/to/cykos.img` and inspect its
partition table with `python3 tools/cykos-disk.py inspect /path/to/cykos.img`.
`format-image` refuses to replace an existing file unless `--force` is given.
These commands operate on image files only; they do not partition or format a
physical disk. The current layout is an MBR table with an EFI System/FAT16
boot partition and an ext2 root partition. UEFI boot uses the removable-media
fallback path on the FAT partition; GPT and native in-OS disk management are
not implemented. Creating UEFI boot files requires `grub-mkstandalone` and
the GRUB x86_64 EFI modules. The polled AHCI and NVMe paths use DMA below
4 GiB and support 512-byte logical sectors; NVMe currently exposes namespace
1 through the first detected controller. Legacy IDE remains available as a
fallback.

Run `python3 -m unittest discover -s tests -v` for host-side image-layout
regression checks, `python3 tools/cykos-disk.py validate bin/images/cykos.img`
to check the MBR, partition bounds, overlap, FAT16 label, and ext superblock,
and `python3 tools/verify-image.py bin/images/cykos.img` to run `e2fsck -fn`
on an extracted copy of the root partition. These checks do not replace
booting the image in an emulator.

For VirtualBox or VMware, create a 32-bit x86 virtual machine with BIOS/Legacy boot enabled and attach the generated disk as IDE, AHCI, or NVMe storage. To use UEFI, enable EFI firmware and boot the generated disk's EFI fallback loader. Start a configured VM with:

```sh
./run.sh virtualbox "CykOS"
./run.sh vmware /path/to/CykOS.vmx
```

QEMU remains available with `./run.sh qemu`.

Startup reports usable RAM from the BIOS E820 map (or the Multiboot2 memory map under UEFI, up to 64 entries) without writing to arbitrary physical addresses; the write test is skipped for firmware and emulator compatibility. The page allocator that backs process memory manages RAM from 48 MiB up to the highest usable address and skips every range the map reserves, such as the ACPI data UEFI firmware keeps at 8 MiB; the live session's RAM disk is reserved as well. The disk check reads and compares representative sectors; it does not write to the disk.

The flat standalone shell has a reserved physical-memory window configured in `config/memory_layout.ld`. Both the shell linker script and kernel loader use linker symbols for the window's base and limit, and the linker rejects a shell image that exceeds it. The reservation is between the shell/app stacks and the dynamic-app arena, separate from the low-memory driver slots and fixed-address app image region.

## Filesystems

The root filesystem uses a Unix-like layout: `/bin` contains the standalone shell, `/usr/bin` contains apps, `/boot/drivers` and `/boot/MODULES.CFG` hold boot drivers, `/etc` contains command configuration, `/usr/share/doc` contains documentation, `/home/user` is the user home, `/tmp` is for temporary files, `/var/log` is reserved for logs, and `/mnt` is the virtual mount point for additional volumes. Existing `/CYKOS` images and `/drive` paths remain readable for compatibility.

The root filesystem is ext2 on an MBR Linux partition; the FAT16 boot
partition holds the boot files. `src/storage/README.md` describes the VFS,
what the ext2 driver supports and how to add a filesystem.

## Shells

CykShell, the console shell, and `/bin/sh`, used by `system()`, make and the
desktop terminal, share one POSIX shell language (`src/user/script.rs`):
pipelines, control structures, functions, expansions, here-documents and
the usual builtins. CykShell runs `/ETC/AUTOEXEC.SHE` at startup and has Tab
completion. `src/user/README.md` describes the language and how the two
shells differ.

## Memory

The kernel uses PAE paging: 64-bit page table entries, physical memory up to
64 GiB and a no-execute bit. Every address space has this layout:

| Addresses | Use |
|---|---|
| `0x00000000`-`0x01FFFFFF` | The low 32 MiB, identity-mapped: the kernel, its stacks and its 4 MiB heap (4-8 MiB). Each process has its own copy of these page tables, so ordinary apps linked low can own pages there. |
| `0x02000000`-`0xBFFFFFFF` | User space. High-address programs (`toolchain/cykos-high.ld`) load at `0x04000000`. Their `brk` heap grows from the end of the program to `0x40000000`, and their `mmap` area runs from there to `0xC0000000`, past the TLS block and the 1 MiB main stack at `0x5EFF0000`-`0x5F100000`. |
| `0xC0000000`-`0xEFFFFFFF` | Physical memory 0-768 MiB ("lowmem"), for the kernel only. Page tables, shared memory, pipe buffers and the live RAM disk are kept here. |
| `0xF0000000`-`0xFF7FFFFF` | Device registers and framebuffers, mapped by `paging_ioremap`. A device may sit anywhere the CPU can address, including 64-bit BARs above 4 GiB. |
| `0xFF800000` and up | Short-lived kernel mappings of frames above lowmem. |

- **Page allocator:** one bit per 4 KiB frame up to the top of RAM.
  - User pages come from above lowmem first, then from lowmem.
  - Kernel structures come from the top of lowmem down.
  - `sysinfo()` and `sysconf(_SC_PHYS_PAGES)` report the totals.
- **Protection:** `mprotect` with `PROT_EXEC` controls execution when the CPU
  has NX. Pages are executable unless a program removes `PROT_EXEC`. A
  system call that would write into a read-only or inaccessible buffer
  fails with `EFAULT`.
- **Requirements:** the CPU needs PAE (every x86 CPU since the Pentium Pro).
  A RAM disk for the live session must fit below 768 MiB.

## Syscalls

The complete numbering is defined once in `libc/include/cykos/syscall.h`, which
the kernel, the C library and C programs include (`#include <cykos/syscall.h>`);
`tests/test_syscall_abi.py` checks the Rust copies in `apps/cykos.rs` and
`src/user/syscall.rs` against it. This is not a complete POSIX environment.

- **Numbers:** the `int 0x80` table uses Linux i386 numbers for the
  implemented POSIX-style subset: `exit` (1), `read` (3), `write` (4), `open`
  (5), `close` (6), `wait` (7), `unlink` (10), `chdir` (12), `chmod` (15),
  `lseek` (19), `getpid` (20), `setuid` (23), `getuid` (24), `access` (33),
  `sync` (36), `rename` (38), `mkdir` (39), `rmdir` (40), `brk` (45), `setgid`
  (46), `getgid` (47), `umask` (60), `truncate`/`ftruncate` (92/93), `flock`
  (143), `chown` (182), `getcwd` (183) and more.
  - CykOS's own calls include `fsync` (240) and `sbrk` (112). `brk` takes an
    absolute address; `sbrk` keeps the old increment-based behaviour.
  - `open` accepts `O_SYNC`, `O_DSYNC` and `O_RSYNC` but does not write
    through yet; call `fsync` to reach the disk.
  - The legacy CykOS filesystem syscalls 105-107 and 118-121 remain for
    existing programs.
  - Failing POSIX file calls return `-errno` (ENOENT, EACCES, EEXIST,
    ENOTDIR, EISDIR, ENOTEMPTY, EBADF, ...), and the C library stores it in
    `errno`.
- **Programs:**
  - Ordinary static ELF applications run at ring 3 with a private 256 KiB
    stack and an app heap capped at 16 MiB, further limited by the usable RAM
    the memory map reports.
  - High-address ELF tools such as the bundled GCC use a separate layout
    with a 1 MiB stack and heap space below their reserved mmap region (see
    Memory).
  - Legacy flat binaries and dynamic applications with kernel imports keep the
    ring 0 compatibility path, which only root may use.
- **Processes:**
  - The kernel schedules tasks preemptively in 10 ms time slices. Every
    thread of every process takes one task slot. The table is sized at boot
    from the RAM: one task for every 4 MiB, between 64 and 1024 tasks
    (`SCHED_TASKS_MIN`, `SCHED_TASKS_MAX` and `SCHED_RAM_PER_TASK_PAGES` in
    `src/kernel/sched.h`). A 2 GB machine gets about 500 tasks. The table and
    each task's 16 KiB kernel stack come from page frames, not the 4 MiB
    kernel heap.
  - Programs can `fork`, `execve`, `waitpid` and connect processes with
    pipes. A forked child gets its own address space holding a copy of its
    parent's user memory. The system reaps children left behind by an
    exiting parent.
  - A forked child that causes a CPU exception is stopped on its own; its
    parent collects exit status 128 plus the exception vector (142 for a
    page fault).
  - Blocking `waitpid`, `poll`, pipe and `/dev/input` waits return `-EINTR`
    when Ctrl+C stops the foreground program.
  - The shell's `wait` command collects the PID and status of the most
    recent completed foreground app.
  - `system()` and `popen()` run commands through `/USR/BIN/SH.BIN` (see
    Shells); CykShell remains the interactive shell.
- **Resources:**
  - Kernel heap allocations, app `brk`/`sbrk` storage and open file
    descriptors are tracked to the active process. They are reclaimed when
    it returns, calls `exit`, is interrupted with Ctrl+C, or faults.
  - Kernel objects that can outlive the process that created them (task
    stacks, address spaces, pipes, sockets) are allocated with
    `kmalloc`/`kcalloc`, which are not reclaimed with the foreground process.
- **Identity:**
  - The foreground app inherits the UID/GID/umask state, which is restored to
    the shell when it exits.
  - There is no login or multiuser session manager, and file permission
    records do not provide a security boundary against ring 0 compatibility
    applications.
- **Files:**
  - Each process may have up to 64 open descriptors. Opens support the
    access, create, exclusive, truncate and append flags.
  - `rename` moves files and directory trees in place. `mv` renames files
    and directories. `/dev/null` and `/dev/zero` are available.
  - File writes are cached by the filesystem. They reach the disk on
    `close`, `fsync`, `sync` (also a command), `reboot` or `shutdown` (also
    the `reboot()` call in `<sys/reboot.h>`), and at
    most about 5 seconds after they were made while files stay open.
  - Descriptors copied by `dup`, `fcntl(F_DUPFD)`, `fork` or `SCM_RIGHTS`
    share one open file description, as POSIX requires: one file offset, and
    status flags (`O_APPEND`, `O_NONBLOCK`) that `fcntl(F_SETFL)` sets for all
    of them.
  - The kernel keeps two kinds of advisory locks, which do not interact:
    POSIX record locks (`fcntl` `F_GETLK`/`F_SETLK`/`F_SETLKW`, per process)
    and `flock` (whole-file, per open file description).
- **C library:**
  - Formatted I/O covers the C99 `printf`/`scanf` conversions, including
    exact, correctly rounded floating-point output (`%f %e %g %a`, also for
    x87 `long double` with `L`), `long long` and positional arguments
    (`%1$d`).
  - `strtof`, `strtod` and `strtold` are correctly rounded, and the integer
    `strto*` functions saturate with `ERANGE`.
  - The math library implements C99 `<math.h>` (trigonometric, hyperbolic,
    exponential, logarithmic, rounding and classification functions, with
    `float` versions) to within one unit in the last place.
- **MS-DOS:** DOS defines no universal protected-mode syscall-number ABI, so
  DOS compatibility is provided only through filesystem and path semantics
  where they naturally overlap.

## File permissions

CykOS applies numeric UID/GID and Unix-style `rwx` mode checks at the VFS
boundary, including shell reads, writes, listings, directory changes, and
deletes. Paths are normalized before permission records are looked up. The
persistent `/ETC/PERMISSIONS.DB` stores up to 128 explicit path records; files
created through CykOS receive the current UID/GID and the active umask. Files
without an explicit record default to root ownership, directories to `0755`,
ordinary files to `0644`, and `.BIN`, `.COM`, and `.SHE` files to `0755`.
Deleted paths lose their permission record. If the permission database cannot
be saved, CykOS reports the operation as failed and denies non-root access
until reboot so unsaved metadata cannot silently authorize later operations.

The shell provides `id`, `whoami`, `users`, `stat <path>`, `access <rwx>
<path>`, `chmod <octal-mode> <path>`, `chown <uid[:gid]> <path>`, and `umask
[octal-mask]`. Root creates up to 32 accounts with `useradd <name> <uid> <gid>
[sudo]`; names use letters, digits, `_`, and `-`, and each UID must be unique.
`usermod <name> sudo|nosudo` changes sudo authorization, and `userdel <name>`
removes an account (numeric file ownership is left unchanged).
Set passwords with `passwd [name]`; password input is not echoed. Password
verifiers are stored in root-only `/ETC/ACCOUNTS.DB` using salted, iterated
SHA-256. Set an initial root password with `passwd root`. `su [name]` switches
the shell identity after password authentication (root can switch without a
password). `sudo <command> [arguments]` runs a shell command as root after
authentication for accounts created with the optional `sudo` flag. `runas
<uid> <gid> <app> [args]` remains available to UID 0 for numeric app launches.
There is no boot login manager, home-directory provisioning, supplementary
group list, symbolic `chmod` syntax, or session isolation; the boot console
starts as root. Root bypasses read and write mode bits; execution still
requires at least one execute bit.

## Driver Builds

Add a `source output [ondemand]` row to `DRIVERS.LST` and run `make`. Each driver is built as a relocatable ELF module; the kernel loads it at a free address and resolves its imports from `src/kernel/exports.c`. Drivers marked `ondemand` are installed but loaded by another module rather than from `MODULES.CFG`.

## Application Linking

Applications can use dynamic or static linking. Set each program's mode in `APP_LINKING.LST` (`APP_NAME dynamic|static`); bundled apps default to static, and `CYKOS_LINK_MODE=static|dynamic` can override the manifest for a build. The kernel identifies ELF `ET_DYN` and `ET_EXEC` files from their headers; existing flat static binaries remain supported. Dynamic ELF32 applications use i386 REL relocations; dependent shared libraries come from `DT_NEEDED`. High-address programs can be linked against shared libraries too (`-specs=cykos-dynamic.specs`, see `toolchain/cykos-dynamic.specs`): the kernel places each library in the program's mmap window, mapping its read-only segments from a file cache that every process using the library shares (a page a relocation must change gets a private copy) and reading the rest from the file, puts the program first in symbol lookup (so libraries use its libc, libstdc++ and unwinder, and its copies of their data), and supports initial-exec TLS against the program's own variables; libc runs the libraries' constructors before `main`. A process may hold any number of modules (the kernel's table and libc's TLS vector grow), and a library any number of `DT_NEEDED` entries. `DYNTEST.BIN` with `LIBDYNTEST.SO` tests this; WebKit's programs use it. An application that imports kernel functions from `src/kernel/exports.c` runs in ring 0 and is therefore refused unless the user is root. Static Rust apps are linked with `src/user/static_elf.ld` and emitted as `ET_EXEC`; they reach the kernel only through `int 0x80`.

The initial Lua port builds the upstream Lua core as a CykOS command. It runs text scripts, supports `-e` and a small interactive prompt, and currently enables the base, coroutine, string, table, and UTF-8 libraries. See `ports/lua/README.md` for current library and runtime limitations.

## Sound

Sound comes from loadable driver modules: the PC speaker, and Intel HDA, which
plays 16-bit stereo PCM streams (`SYS_SOUND_STREAM_*`, used by Doom and the
`cykplay` media player). The kernel picks the driver with the most capabilities
and falls back to programming the PC speaker itself. Programs use the
`SYS_SOUND_*` syscalls (tones, chimes, samples, volume, PCM streams). `src/drivers/README.md` has the
driver table, the syscalls, the capability flags and the Rust API. Test
programs such as `/USR/BIN/TESTS/SOUNDTEST.BIN` (audio capabilities) and
`/USR/BIN/TESTS/GFXDEMO.BIN` (VGA graphics) are installed under
`/USR/BIN/TESTS` and have no command aliases.

## Hardware limitations

- **Keyboard:** The loadable keyboard module retains the kernel's IRQ1/i8042
  PS/2 input path. USB HID boot keyboards are added through `CYKUSB.DRV` and
  feed the same keyboard event queue.
- **USB:** The loadable `CYKUSB.DRV` module provides UHCI, OHCI, EHCI, and xHCI
  host controllers for directly connected USB HID boot keyboards and USB mass-storage devices using the Bulk
  Only Transport protocol, including devices with multiple logical units. FAT16
  USB volumes can be mounted as extra drives.
  USB hubs, hot-plug discovery, non-boot HID devices, UAS storage, and USB
  booting are not implemented. The xHCI backend currently initializes one
  controller.
- **PC Speaker:** Modern x64 hardware frequently has no physical PC speaker connected to port 0x61, so the driver loads without error but is silent on real machines.
- **QEMU:** QEMU on WSL/Fedora ARM may not have the `pcspk`/`isa-pcspk` device compiled in. Use `./run.sh qemu` and check for `[run.sh] QEMU audio:` output. If no PC speaker device is available, sound will be silent regardless of driver correctness.
- **HDA Audio:** Detected via PCI but playback is not yet implemented. Full HDA sample playback (DMA buffers, codec init) is planned future work.

The current hardware target is 32-bit x86 BIOS or GRUB Multiboot2 UEFI boot in
QEMU and compatible PCs. Storage support is IDE (bus-master DMA or PIO), polled AHCI, and NVMe
namespace 1 on the first discovered controller. USB support is limited to the
documented UHCI/OHCI/EHCI/xHCI boot-keyboard and BOT mass-storage paths. HDA
playback, USB hubs and hot-plug, UAS, USB boot, GPT, and native partition
management are outside the implemented support set.

CykOS runs in 32-bit protected mode with PAE paging on x64 hardware (see [Memory](#memory)); audio programming uses legacy x86 I/O ports (PIT 0x42/0x43, speaker 0x61), available in protected mode.

## Graphics

The generic display driver uses standard VGA modes only: text mode (0), 640x480 16-color planar mode 12h (1), and 320x200 256-color mode 13h (2). Mode 3 remains accepted as an alias for mode 1 for compatibility. The 640x480 mode uses the VGA planar aperture and exposes no linear framebuffer; the 320x200 mode exposes an 8-bit indexed framebuffer.

`gfx_get_info` reports the active dimensions, byte pitch, pixel format, and framebuffer pointer. `gfx_framebuffer` returns a pointer for mode 2; mode 1 is planar and has no linear framebuffer. `gfx_set_palette` can replace 16 VGA palette entries in mode 1 or all 256 DAC entries in mode 2 using RGB8 triples.

Bitmap drawing accepts pitched `INDEX8`, `RGB332`, `RGB24`, and `RGBA32` data. `INDEX8` uses `0xFF` as transparent; `RGBA32` uses a zero alpha as transparent and blends partial alpha with the destination. Rows are top-to-bottom, pixels left-to-right, and stride is measured in bytes. The graphics syscalls for mode control, display information, bitmap drawing, and palette updates are 187 and 196–199.

On a Bochs VBE compatible adapter (QEMU `-vga std`, VirtualBox) modes 4–8 select 640x480, 800x600, 1024x768, 1280x720 and 1280x1024 with 32-bit `0x00RRGGBB` pixels. Mode 9 is the display's own size: the resolution the UEFI firmware chose, or 1024x768 when it chose none.

On a UEFI machine without such an adapter, such as real hardware, the same modes use the framebuffer the firmware's GOP set up, which GRUB passes on. Its resolution cannot change, so mode 9 fills it and modes 4–8 are shown centred on black; a mode larger than the framebuffer is refused. This needs a 32-bit `0x00RRGGBB` framebuffer, which is what UEFI firmware normally provides. VGA modes 1–3 are not available there.

In one of these modes a ring-3 program can map the video memory with `SYS_GFX_MAP` (241). It returns the user address, at most 32 MiB of video memory starting with the visible screen, and stores the mapped size through its optional `unsigned*` argument. The caller then owns the screen. Other processes get `-EBUSY` from the mode, drawing and map syscalls; a forked child shares the mapping but not the ownership. `SYS_GFX_INFO` reports the mapping as the framebuffer pointer to the owner and a null pointer to everyone else. Ownership ends with `SYS_GFX_UNMAP` (242) or when the owner exits, is stopped with Ctrl+C, or faults; in the last three cases the screen returns to the text console. The video memory is mapped write-combining through the CPU's page attribute table (PAT), in the kernel and in the display server, which makes drawing to the screen several times faster than an uncached mapping; other device memory stays uncached. While any graphics mode is active the kernel console draws nothing: kernel messages are held and printed once text mode returns, as application output already was. On UEFI, returning to text re-enters the firmware's framebuffer mode instead of VGA text mode. There the kernel draws the 80x25 text console itself, in the Spleen 8x16 font (`third_party/spleen-2.1.0`) arranged in code page 437 like the VGA font, so text and box-drawing characters look the same as on BIOS; `tools/psf2console.py` generates the table at build time. `/USR/BIN/TESTS/FBTEST.BIN [MODE] [SECONDS]` checks the mapping and ownership rules, and `FBTEST.BIN crash` checks that a fault while holding the screen returns to the text console.

## Input devices

`/dev/input` delivers the keyboard and mouse to one program at a time, normally a display server; the records and key codes are defined in `libc/include/cykos/input.h` (`#include <cykos/input.h>`). Opening it grabs both devices: a second open gets `-EBUSY`, key presses stop reaching the console and the raw key and mouse syscalls (`SYS_TRY_KEY_EVENT` reports nothing, `SYS_MOUSE_POLL` returns `-EBUSY`), and Ctrl+C becomes an ordinary key. `read` returns whole 24-byte `cyk_input_event_t` records (`-EINVAL` for a smaller buffer) and blocks until one arrives, or returns `-EAGAIN` with `O_NONBLOCK`; `poll` reports `POLLIN` while events wait. Each event carries a millisecond timestamp, a type (key, motion, button or wheel), a Linux input code (`CYK_KEY_*`, `CYK_BTN_LEFT/RIGHT/MIDDLE`), a value (release 0, press 1, auto-repeat 2, or wheel steps with negative meaning up), the pointer position clamped to the screen, the motion delta with y growing downwards, and the modifier, lock and held-button state. Consecutive motion is merged and the oldest events are dropped once 256 are waiting. Forked children and `dup` share the descriptor, and the grab ends when the last copy is closed.

Ctrl+Alt+Backspace is the emergency exit while input is grabbed: it ends the grab, returns the screen to the text console, stops the foreground program as Ctrl+C would, and ends every forked process with status 137. A descriptor whose grab was ended from outside reads `-EIO` and polls `POLLERR`. `/USR/BIN/TESTS/INPUTTEST.BIN` checks these rules, `INPUTTEST.BIN watch [SECONDS]` prints events until Esc, and `INPUTTEST.BIN hang [child] [nofb]` takes the screen and input and then spins so the emergency key can be tried.

## Shared memory

Processes share memory through POSIX shared memory objects, the way a display server and its clients exchange window buffers. `shm_open("/name", flags, mode)` opens or creates the object `/dev/shm/name` (names are case-insensitive, up to 31 characters), `ftruncate` sets its size (up to 64 MiB, new bytes read as zero), and `mmap(..., MAP_SHARED, fd, offset)` maps it; every mapping, in any process, sees the same memory. Objects keep their name until `shm_unlink` and their memory until the last descriptor and mapping are gone. `memfd_create` (356) makes a nameless object. `read`, `write` (which grows the object), `lseek` and `fstat` work on the descriptors as on files, and objects carry an owner and mode like files. `PROT_WRITE` mappings need a descriptor opened read-write; a mapping without `PROT_WRITE` is read-only and a write to it faults. Shrinking an object below a page that is still mapped fails with `EBUSY`, and mapping beyond its size fails with `ENXIO`. A `memfd_create(name, MFD_ALLOW_SEALING)` object takes Linux-style seals through `fcntl(F_ADD_SEALS)` and `fcntl(F_GET_SEALS)`. `F_SEAL_SHRINK` and `F_SEAL_GROW` stop size changes, and `F_SEAL_WRITE` stops `write` and writable mappings; it fails with `EBUSY` while a writable mapping exists. `F_SEAL_SEAL` stops further seals. Refused changes fail with `EPERM`, except a `write` into a write-sealed object, which fails with `EIO`. Objects made without the flag start sealed with `F_SEAL_SEAL`.

`mmap(MAP_SHARED | MAP_ANONYMOUS)` makes memory that forked children share with their parent; `MAP_PRIVATE` anonymous memory is still copied on fork. `MAP_PRIVATE` of an object is a private copy, `MAP_PRIVATE` of a regular file, and a read-only `MAP_SHARED` one, read the file into private memory (in the C library; a read-only shared mapping does not see later writes to the file), and `/dev/zero` maps as anonymous memory; a writable `MAP_SHARED` mapping of a regular file is not supported (`ENODEV`). Ordinary programs get shared mappings in a 192 MiB window at `0x50000000`; high-address programs such as GCC use their mmap window. The C library's `mmap` uses Linux `old_mmap` (90), which takes all six arguments; the four-argument anonymous `SYS_MMAP` (211) remains. `pread` and `pwrite` are also available. `/USR/BIN/TESTS/SHMTEST.BIN` checks these rules and that freed objects return their memory.

## Local sockets

AF_UNIX sockets connect processes on the machine (`#include <sys/un.h>`), as a display server and its clients do. `SOCK_STREAM`, `SOCK_DGRAM` and `SOCK_SEQPACKET` are supported, through `socket`, `bind`, `listen`, `accept`, `connect`, `socketpair` (360), `send`/`recv`, `sendto`/`recvfrom`, `sendmsg`/`recvmsg` (370/372), `read`/`write`, `shutdown`, `getsockname`/`getpeername` and `poll`. A name is a path, relative to the working directory and case-insensitive like file names, or an abstract name (`sun_path[0] == 0`). It exists only while a socket is bound to it: binding a name in use fails with `EADDRINUSE`, and `unlink` or closing the socket releases it; no file appears on disk, but while the name is bound `stat` reports it as a socket (`S_ISSOCK`). `connect` completes at once and waits in the listener's queue (up to 32) for `accept`; closing a listener ends the connections still waiting. Each socket can hold 64 KiB of unread data; a full queue blocks the sender, or gives `EAGAIN` without blocking. Datagrams and SEQPACKET records keep their boundaries (`MSG_TRUNC` reports a cut datagram), and `recvfrom` reports a datagram's sender. Closing one end of a connection gives the other end end-of-file, `POLLHUP` and `EPIPE` on writes.

Messages carry descriptors with `SCM_RIGHTS` control messages (`CMSG_*` macros, up to 32 per message): any open descriptor can be passed, such as a `memfd_create` buffer, a pipe or another socket. The receiver gets new descriptor numbers for the same objects, each with its own file position. On a stream, descriptors arrive with the bytes they were sent with: a read stops before data that carries descriptors. Descriptors that do not fit in the receiver's control buffer are closed and `MSG_CTRUNC` is set, and those never received are closed with the socket. `getsockopt(SO_PEERCRED)` gives the process, user and group at the other end: the client for an accepted connection, the server for a connecting one. `sendmsg`/`recvmsg` also gather and scatter on TCP and UDP sockets. Limits: the console descriptors 0–2 cannot be passed, and a socket that is sent over itself and never received stays open. `/USR/BIN/TESTS/UNIXTEST.BIN` checks these rules.

## Network interfaces

`getifaddrs` (`<ifaddrs.h>`) lists `lo` (127.0.0.1/8) and, with a network card, `eth0`. `eth0` has `IFF_RUNNING` while its link is up, and has an address, netmask and broadcast address once DHCP has given one. `if_nametoindex`, `if_indextoname` and `if_nameindex` know both interfaces (1 and 2). The card's state comes from `SYS_NET_INFO` (253). `cyk_net_get_info` (`<cykos/netinfo.h>`) returns it whole: the link, the MAC address, the address, netmask, gateway and name server, the packet counts and the card's name. Without a card it fails with `ENODEV`. The desktop bar shows it.

## Pseudo-terminals

A pseudo-terminal lets a program, such as a terminal window, run others as if they were typing at a console. Opening `/dev/ptmx` creates one and returns its master side; `grantpt`, `unlockpt` and `ptsname` give the slave, `/dev/pts/N`, which the programs use as their terminal. `openpty`, `login_tty` and `forkpty` (`#include <pty.h>`) do these steps and start a child with the slave as its descriptors 0–2. Up to 16 ptys can be open at once.

The slave has a Linux-style line discipline, set with `tcgetattr`/`tcsetattr`. In canonical mode, the default, input is delivered a line at a time and can be edited with erase, word erase and kill; `^D` ends a line or gives end-of-file. Input is echoed, CR becomes NL on input and NL becomes CR NL on output. `cfmakeraw` turns this off, and `VMIN`/`VTIME` then set how much a read waits for. The window size is set with `TIOCSWINSZ` on the master and read with `TIOCGWINSZ`; `FIONREAD`, `tcflush`, `TIOCGPTN` and `TIOCSPTLCK` are also supported.

The first process to open the slave without `O_NOCTTY`, or one that calls `TIOCSCTTY` (as `login_tty` does), is the session leader. CykOS has no signals, so the interrupt keys stop processes instead: `^C` stops every other process using the slave with status 130 and `^\` with status 131, even one that never calls the kernel, while the leader (a shell) keeps running. Closing the last master descriptor hangs up the terminal: the processes on the slave are stopped with status 129 and its reads return end-of-file. Once every slave is closed, master reads fail with `EIO`. Limits: no job control (`^Z` is ignored), no process groups and no `/dev/tty`. `/USR/BIN/TESTS/PTYTEST.BIN` checks these rules, including a shell run through `forkpty`.

Each process has its own working directory: `chdir` in a program changes only that program and the children it starts afterwards, and the shell's directory is unchanged when the program exits.

## Desktop

CykOS has a desktop, CykDE, in colour; where CykOS-65 on the 6502 stays
one-bit, CykOS-x86 shares its logo, band and font (see "Design" in
`desktop/README.md`). `startde` starts the window server `cykws`, which
composes windows from shared buffers, and a session with the bar
`cykpanel`: a Home tab (programs, About, Log Out, Restart, Shut Down), a
Windows tab and the clock. Its
programs are a terminal, a file manager, a text editor, an image viewer,
settings, a graphics demo, Doom and the web browsers. They are built on
`libcykgfx` (2D drawing, fonts, PNG/JPEG/WebP), `libcykwin` (the window
protocol and clipboard) and the `cykui` toolkit. `desktop/README.md`
describes the libraries, the server and its protocol, window management,
the session settings (`/etc/cykde/session.conf`) and each program.

## X11

The X Window System runs inside the desktop (ports `x11-libs`, `xorg-server` and `x11-apps`; see `ports/README.md`). `Xcykws` is the X.Org 21.1 server with a CykOS display driver: its screen is one cykws window, which X clients draw into.

```
Xcykws :0 &                  # -screen WIDTHxHEIGHT, -title TEXT
DISPLAY=:0 twm &
DISPLAY=:0 xclock &
```

- **Screen:** depth 24, the size of the desktop less the bar unless `-screen` is given. X draws into its own framebuffer, and the damaged parts are copied into the window. RENDER, RANDR (one fixed size), Composite, XInput 2, XKB and XTEST are available; GLX and MIT-SHM are not.
- **Input:** keys use the evdev keycodes (code + 8) with the `evdev` XKB rules and the US layout; the server compiles its keymap with `/usr/bin/xkbcomp` from `/usr/share/X11/xkb`. The pointer is absolute over the window, and the wheel is buttons 4 and 5. Keys held when the window loses focus are released.
- **Connections:** clients connect through `/tmp/.X11-unix/X<display>`. The server does not listen on TCP. Fonts are the server's built-in `fixed` and `cursor`.
- **Programs:** twm, xeyes, xclock, xlogo, xdpyinfo, xsetroot, xev and xkbcomp. Closing the window ends the server. As usual for X, the server resets when its last client disconnects.

## DoomGeneric

The `doom` command builds the stock DoomGeneric sources with its upstream Makefile, using a separate CykOS platform shim, the CykOS libc, and a static i386 link. Doom runs in ring 3 with its own stack and a bounded heap backed by contiguous RAM reported by BIOS E820. Its framebuffer output uses the bitmap syscall rather than a direct VGA pointer. The shareware `DOOM1.WAD` is bundled under `/USR/SHARE/GAMES/DOOM`; the CykOS platform shim supplies that path by default. Run `doom -iwad /path/to/game.wad` to select another compatible IWAD. The Makefile drives the build (`make bin/DOOM.BIN`).

`cykdoom` (`apps/doom/doomgeneric_cykwin.c`, `make bin/CYKDOOM.BIN`) is the same game in a desktop window. It shares the sound code with `doom`. The 320x200 picture is scaled to the window at Doom's 4:3 shape, with black bars as needed; `-smooth` filters it. Keys held when the window loses focus are released, and closing the window quits the game.
