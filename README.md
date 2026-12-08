# CykOS-x86
The Beginning of my Operating System Development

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
- **Processes:** preemptive scheduling of up to 64 tasks; `fork`,
  `execve`, `waitpid` and pipes; kernel threads behind pthreads and futexes;
  user signal delivery (`sigaction`, `siginfo_t`, masks, `sigsuspend` and
  `pthread_kill`, including the nested SIGUSR1 suspend/resume pattern WTF uses;
  tested in QEMU, with some POSIX semantics still incomplete);
  `mmap`, `mprotect` and `madvise`; shared memory; Unix sockets with
  descriptor passing; pseudo-terminals.
- **Storage:** IDE, AHCI, NVMe and USB mass storage; FAT16, FAT32 and an
  ext2 root.
- **Networking:** e1000, DHCP, TCP/IP sockets and DNS; HTTPS through
  wolfSSL (curl, git).
- **Input and output:** PS/2 and USB keyboards, a mouse, the Bochs/QEMU
  display and UEFI framebuffers, PC speaker sound.
- **Desktop:** a window server (`cykws`), the `cykui` toolkit, a terminal,
  file manager, text editor, image viewer, settings, Doom, and the Links
  and NetSurf browsers.
- **Toolchains:** a GCC 16.2 cross compiler (`make cross-toolchain`) and a
  native GCC 16.2 with binutils 2.45 and libstdc++ (`make native-toolchain`),
  plus the older bundled GCC 4.6.4.
- **Ports:** make, git 2.56.1 with HTTPS, ICU 79.1, and JavaScriptCore from
  WPE WebKit 2.54.4 (the `jsc` shell); libpsl 0.21.5, nghttp2 1.65.0,
  OpenSSL 3.4.1, libsoup 3.6.5, and the glib-networking OpenSSL GIO module
  are staged. Mesa 24.3.4 softpipe provides staged surfaceless EGL/GLES2,
  and libwpe 1.16.2 builds against it. The EGL QEMU smoke test still faults
  during shared-library loading, and WebKit configuration currently needs
  libepoxy. GLib uses its `poll` loop, so `epoll` and `eventfd` are not
  currently required.

**Planned, roughly in order**
1. **Web engine:** finish the EGL shared-library runtime and port the missing
   libepoxy dependency, then build WebCore/WebKit. Add a CykOS WPE backend
   that composites in software and presents frames through `libcykwin`.
   See `ports/wpewebkit/README.md` for the verification checklist.
2. **Kernel features the engine needs:**
   - remaining signal semantics only if WebKit requires them (`SA_RESTART`,
     alternate signal stacks and synchronous fault-to-signal delivery);
   - triple-indirect blocks in ext2, so files can be larger than about 64 MiB.
3. **Memory:** copy-on-write `fork` and pages allocated on first touch (today
   both copy or allocate every page at once); more kernel heap than the
   current 4 MiB.
4. **x86_64:** a 64-bit kernel and userland after the browser work. The PAE
   page tables already use the long-mode entry format.

Known limits are listed under [Hardware Limitations](#hardware-limitations)
and [Memory](#memory).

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

CykShell's Tab completion resolves command names in the first token and file or directory names in later tokens. It uses the mounted VFS directory listing, compares names case-insensitively, appends `/` for a directory, and adds a space after a completed file. Ctrl+L clears the terminal and redraws the prompt and any command line currently being edited.

CykShell reads the optional `/ETC/AUTOEXEC.SHE` script after its startup banner and before showing the first prompt. The image builder installs the repository's `AUTOEXEC.SHE` template at that path; edit the template to select startup commands.

CykShell is a scripting shell. Its command language is the POSIX shell language, from `src/user/script.rs`, the engine it shares with `/bin/sh`:

- Lists, pipelines and grouping: `;`, `&`, `&&`, `||`, `!`, `|` (any number of stages), `( ... )` and `{ ...; }`.
- Control structures: `if`/`elif`/`else`, `while`, `until`, `for`, `case` (with glob patterns), functions (`name() { ...; }`) with `local` and `return`, `break`/`continue N`.
- Expansions: `$VAR`, `${VAR}` and its operators (`:-`, `:=`, `:?`, `:+`, `#`, `##`, `%`, `%%`, `${#VAR}`, and bash's `${VAR/pat/rep}`, `${VAR:off:len}`, `${VAR^^}`, `${VAR,,}`), `$(...)` and backquotes, `$((...))` arithmetic (C operators, `x++`, `?:`, assignments, `0x`/octal/`BASE#digits`), `~`, field splitting on `$IFS`, and globbing with `*`, `?` and `[...]` (case-insensitive on the CykOS filesystem). Special parameters: `$?`, `$#`, `$@`, `$*`, `$0`-`$9`, `$$`, `$!`, `$-`.
- Redirections: `<`, `>`, `>>`, `<>`, `>&N`, `<&N`, `N>&-`, here-documents (`<<EOF`, `<<-EOF`, quoted delimiters), on any command, loop or group.
- Builtins of the language: `:`, `.`/`source`, `eval`, `exec`, `exit`, `export`, `readonly`, `unset`, `set` (`-e`, `-u`, `-x`, `-f`, `-v`, `--`), `shift`, `trap` (on `EXIT`), `read`, `echo`, `printf`, `test`/`[`, `cd`, `pwd`, `type`, `command`, `wait`, `getopts`, `true`, `false`.

Every command sets `$?`: CykShell's own commands (`ls`, `cat`, `grep`, `rm`, ...) report failure with status 1, programs with their exit code, and a command that is not found with 127. A line whose `if`, loop, quote or here-document is not finished is continued after a `> ` prompt; Ctrl+C abandons it, and also stops a running loop. Pipelines between CykShell's commands and programs run their stages one after the other through in-memory pipes, and a command followed by `&` runs in the foreground (`wait` reports the last program's PID and status). `run FILE [ARGS]` runs a script file (`.SHE` files run when named as commands), with `$0` and the positional parameters set; scripts may call scripts eight deep. CykShell's text tools read the named files or the pipeline's input (`-`): `grep [-ivcnlqhH] [-e TEXT] TEXT [FILE...]` matches literal text (not regular expressions), `head`/`tail [-n N] [FILE...]` show ten lines by default, and `wc [-lwc] [FILE...]` counts; `ls` lists the current directory or the one given. `/USR/BIN` has programs of the same names for `/bin/sh`, and `yes`. In a CykShell pipeline each stage's output is held in a 64 KiB buffer; once it is full, further writes fail with `EPIPE`, so `yes | head` ends.

`/bin/sh` (`/USR/BIN/SH.BIN`, from `src/user/sh.rs`) is the same language as a standalone program, used by `system()`, `popen()`, make and the desktop terminal. Pipeline stages and `&` run as concurrent processes (`fork`/`execve`/`pipe`). It runs `sh -c COMMAND [NAME ARGS...]`, `sh FILE [ARGS...]`, or reads commands from standard input (interactively, with `$PS1`/`$PS2` prompts, when that is a terminal); `-e`, `-u`, `-x`, `-f`, `-v` and `-i` are accepted. On a pseudo-terminal it leads (the desktop terminal's shell), Ctrl+C stops the running program as before and also the rest of the command line, loops included: the kernel spares the session leader, which polls the CykOS ioctl `TIOCCYKINTR` for the keys typed. Called by the name of one of its builtins (`echo`, `printf`, `test`, `[`, `true`, `false`, `pwd`), it runs that builtin; the image installs those names in `/USR/BIN` for programs such as make that run them without a shell.

The VFS probes registered filesystem drivers and mounts the first supported volume. The ext2 backend is registered before FAT16/FAT32 and probes MBR Linux partitions (type `0x83`); it supports 1 KiB blocks, ordinary ext2 directory entries, sparse-file reads, and direct, single-indirect, and double-indirect file blocks. It supports file creation, whole-file replacement, deletion, directory creation, and removal of empty directories. Whole-file replacement writes a new inode and switches the directory entry after the new contents are ready; failed cleanup places the mount into a write-protected state. This reduces exposure to interrupted rewrites and reports later writes as failures. It does not provide power-loss atomicity: ext2 metadata updates have no journal or recovery pass. The driver uses compatibility case-insensitive path lookup and rejects unsupported feature flags. The image builder creates an 80 MiB disk when no bundled toolchain is present, and a 256 MiB disk when it is bundled. The FAT16 BIOS boot partition contains the boot files, and the ext2 root partition contains the complete OS tree. The bootloader still loads the kernel from FAT16; after startup, ext2 provides `/`. FAT16 root mounting remains as a legacy fallback for older disk images. Triple-indirect files are unsupported. Building the image requires `mke2fs` and `debugfs` from e2fsprogs.

Filesystem code should implement the `vfs_driver_t` operations in `vfs.h` and register its driver in `vfs_mount_root()` in `vfs.c`. Existing FAT16 entry points remain available for compatibility, but kernel, shell, and bundled app I/O use the VFS.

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

The `int 0x80` table uses Linux i386 numbers for the implemented POSIX-style subset: `exit` (1), `read` (3), `write` (4), `open` (5), `close` (6), `wait` (7), `unlink` (10), `chmod` (15), `getpid` (20), `setuid` (23), `getuid` (24), `access` (33), `chdir` (12), `lseek` (19), `mkdir` (39), `rmdir` (40), `setgid` (46), `getgid` (47), `umask` (60), `brk` (45), `sync` (36), `chown` (182), and `getcwd` (183); `fsync` is CykOS syscall 240. Ordinary static ELF applications run at ring 3 with a private 256 KiB stack and an app heap capped at 16 MiB, further limited by usable RAM reported by the memory map. High-address ELF tools such as the bundled GCC use a separate layout with a 1 MiB stack and heap space below their reserved mmap region. Kernel heap allocations, app `brk`/`sbrk` storage, and open file descriptors are tracked to the active process and reclaimed when it returns, calls `exit`, is interrupted with Ctrl+C, or faults. The kernel schedules up to 64 tasks preemptively in 10 ms time slices. Programs can `fork`, `execve`, `waitpid` and connect processes with pipes; a forked child gets its own address space holding a copy of its parent's user memory, and children left behind by an exiting parent are reaped by the system. A forked child that causes a CPU exception is stopped on its own; its parent collects exit status 128 plus the exception vector (142 for a page fault). Blocking `waitpid`, `poll`, pipe and `/dev/input` waits return `-EINTR` when Ctrl+C stops the foreground program. Kernel objects that can outlive the process that created them, such as task stacks, address spaces, pipes and sockets, are allocated with `kmalloc`/`kcalloc`, which are not reclaimed with the foreground process. The shell's `wait` command collects the most recent completed foreground app's PID and status. `system()` and `popen()` run commands through `/USR/BIN/SH.BIN`, the POSIX shell described above; CykShell remains the interactive shell. UID/GID/umask state is inherited by the foreground app and restored to the shell when it exits. There is no login or multiuser session manager, and file permission records do not provide a security boundary against ring 0 compatibility applications. Legacy flat binaries and dynamic applications with kernel imports retain the ring 0 compatibility path, which only root may use. Each process may have up to 64 open descriptors. File opens support the access, create, exclusive, truncate and append flags. Failing POSIX file calls return `-errno` (ENOENT, EACCES, EEXIST, ENOTDIR, EISDIR, ENOTEMPTY, EBADF, ...), and the C library stores it in `errno`. `rename` (38) moves files and directory trees in place and `truncate`/`ftruncate` (92/93) resize files. `brk` takes an absolute address; the old increment-based behavior remains as CykOS `sbrk` syscall 112. Legacy CykOS filesystem syscalls 105-107 and 118-121 remain for existing programs. The complete numbering is defined once in `libc/include/cykos/syscall.h`, which the kernel, the C library and C programs include (`#include <cykos/syscall.h>`); `tests/test_syscall_abi.py` checks the Rust copies in `apps/cykos.rs` and `src/user/syscall.rs` against it. File writes are cached by the filesystem and reach the disk on `close`, `fsync`, `sync`, `reboot` or `shutdown`. The C library's formatted I/O covers C99 `printf`/`scanf` conversions including exact, correctly rounded floating-point output (`%f %e %g %a`, also for x87 `long double` with `L`), `long long` and positional arguments (`%1$d`); `strtof`, `strtod` and `strtold` are correctly rounded and the integer `strto*` functions saturate with `ERANGE`. The math library implements C99 `<math.h>` (trigonometric, hyperbolic, exponential, logarithmic, rounding and classification functions, with `float` versions) to within one unit in the last place. `/dev/null` and `/dev/zero` are available, and `mv` renames files and directories. This is not a complete POSIX environment. MS-DOS does not define a universal protected-mode syscall-number ABI, so DOS-specific compatibility is provided only through filesystem/path semantics where they naturally overlap.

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

Applications can use dynamic or static linking. Set each program's mode in `APP_LINKING.LST` (`APP_NAME dynamic|static`); bundled apps default to static, and `CYKOS_LINK_MODE=static|dynamic` can override the manifest for a build. The kernel identifies ELF `ET_DYN` and `ET_EXEC` files from their headers; existing flat static binaries remain supported. Dynamic ELF32 applications use i386 REL relocations; dependent shared libraries come from `DT_NEEDED`. An application that imports kernel functions from `src/kernel/exports.c` runs in ring 0 and is therefore refused unless the user is root. Static Rust apps are linked with `src/user/static_elf.ld` and emitted as `ET_EXEC`; they reach the kernel only through `int 0x80`.

The initial Lua port builds the upstream Lua core as a CykOS command. It runs text scripts, supports `-e` and a small interactive prompt, and currently enables the base, coroutine, string, table, and UTF-8 libraries. See `ports/lua/README.md` for current library and runtime limitations.

## Sound

CykOS uses a **modular, auto-detecting sound subsystem** designed for game porting (e.g., DoomGeneric-style audio):

### Driver Architecture

The sound subsystem loads multiple Level 2 driver modules and auto-selects the best one based on capability bitmask (`SOUND_CAP_*`):

| Driver | Source | Load Address | Capabilities |
|--------|--------|--------------|--------------|
| PC Speaker | `src/drivers/pcsounddrv.c` | `0x50000` | TONE, CHIME, VOLUME |
| HDA Audio | `src/drivers/hdasound.c` | `0x54000` | Detection only (playback TBD) |

- **Driver selection:** `modload` loads all sound drivers from `/BOOT/MODULES.CFG`, calls each driver's `get_caps()`, and auto-selects the one with the highest capability score.
- **Manual override:** Applications can enumerate all drivers via `modload_get_all_sound_drivers()` and select a specific one via `modload_select_sound_driver()`.
- **Kernel fallback:** If no driver is loaded or a driver doesn't support a feature, the kernel falls back to direct PC speaker programming (PIT channel 2 + port 0x61).

### Syscalls (`int 0x80`)

| Syscall | Number | Description |
|---------|--------|-------------|
| `SYS_SOUND_TONE` | 184 | `sound_tone(freq, ms)` — play a tone |
| `SYS_SOUND_CHIME` | 185 | `sound_chime()` — play alert melody |
| `SYS_SOUND_SET_VOLUME` | 192 | `sound_set_volume(volume)` — set volume 0-100 |
| `SYS_SOUND_PLAY_SAMPLE` | 193 | `sound_play_sample(data, len, freq_hz)` — play digitized sample |
| `SYS_SOUND_STOP` | 194 | `sound_stop()` — stop all audio |
| `SYS_SOUND_GET_CAPS` | 195 | `sound_get_caps()` — query driver capabilities |

### Sound Capability Flags (`SOUND_CAP_*`)

| Flag | Value | Meaning |
|------|-------|---------|
| `SOUND_CAP_NONE` | 0x00 | No audio capability |
| `SOUND_CAP_TONE` | 0x01 | Can play tone(freq, ms) |
| `SOUND_CAP_CHIME` | 0x02 | Can play chime melody |
| `SOUND_CAP_SAMPLE` | 0x04 | Can play digitized samples |
| `SOUND_CAP_MUSIC` | 0x08 | Can play background music |
| `SOUND_CAP_VOLUME` | 0x10 | Volume control supported |
| `SOUND_CAP_ALL` | 0xFF | All capabilities |

### Userland API (Rust `apps/cykos.rs`)

```rust
cykos::sound_tone(freq, ms)        -> i32
cykos::sound_chime()                -> i32
cykos::sound_set_volume(volume)     -> i32  // 0-100
cykos::sound_play_sample(data, len, freq_hz) -> i32
cykos::sound_stop()                 -> i32
cykos::sound_get_caps()             -> u32  // SOUND_CAP_* bitmask
```

Used by `apps/soundtest.rs` and `apps/games/cykis.rs`. Suitable for porting DoomGeneric and similar software.

### Testing

Test and demonstration binaries are installed under `/USR/BIN/TESTS` and are not added to the normal command aliases. For example, run `/USR/BIN/TESTS/SOUNDTEST.BIN` to inspect audio capabilities, or `/USR/BIN/TESTS/GFXDEMO.BIN` to inspect VGA graphics.

### Hardware Limitations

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

Processes share memory through POSIX shared memory objects, the way a display server and its clients exchange window buffers. `shm_open("/name", flags, mode)` opens or creates the object `/dev/shm/name` (names are case-insensitive, up to 31 characters), `ftruncate` sets its size (up to 64 MiB, new bytes read as zero), and `mmap(..., MAP_SHARED, fd, offset)` maps it; every mapping, in any process, sees the same memory. Objects keep their name until `shm_unlink` and their memory until the last descriptor and mapping are gone. `memfd_create` (356) makes a nameless object. `read`, `write` (which grows the object), `lseek` and `fstat` work on the descriptors as on files, and objects carry an owner and mode like files. `PROT_WRITE` mappings need a descriptor opened read-write; a mapping without `PROT_WRITE` is read-only and a write to it faults. Shrinking an object below a page that is still mapped fails with `EBUSY`, and mapping beyond its size fails with `ENXIO`.

`mmap(MAP_SHARED | MAP_ANONYMOUS)` makes memory that forked children share with their parent; `MAP_PRIVATE` anonymous memory is still copied on fork. `MAP_PRIVATE` of an object is a private copy, `MAP_PRIVATE` of a regular file reads the file into private memory (in the C library), and `/dev/zero` maps as anonymous memory; `MAP_SHARED` of a regular file is not supported (`ENODEV`). Ordinary programs get shared mappings in a 192 MiB window at `0x50000000`; high-address programs such as GCC use their mmap window. The C library's `mmap` uses Linux `old_mmap` (90), which takes all six arguments; the four-argument anonymous `SYS_MMAP` (211) remains. `pread` and `pwrite` are also available. `/USR/BIN/TESTS/SHMTEST.BIN` checks these rules and that freed objects return their memory.

## Local sockets

AF_UNIX sockets connect processes on the machine (`#include <sys/un.h>`), as a display server and its clients do. `SOCK_STREAM`, `SOCK_DGRAM` and `SOCK_SEQPACKET` are supported, through `socket`, `bind`, `listen`, `accept`, `connect`, `socketpair` (360), `send`/`recv`, `sendto`/`recvfrom`, `sendmsg`/`recvmsg` (370/372), `read`/`write`, `shutdown`, `getsockname`/`getpeername` and `poll`. A name is a path, relative to the working directory and case-insensitive like file names, or an abstract name (`sun_path[0] == 0`). It exists only while a socket is bound to it: binding a name in use fails with `EADDRINUSE`, and `unlink` or closing the socket releases it; no file appears on disk. `connect` completes at once and waits in the listener's queue (up to 32) for `accept`; closing a listener ends the connections still waiting. Each socket can hold 64 KiB of unread data; a full queue blocks the sender, or gives `EAGAIN` without blocking. Datagrams and SEQPACKET records keep their boundaries (`MSG_TRUNC` reports a cut datagram), and `recvfrom` reports a datagram's sender. Closing one end of a connection gives the other end end-of-file, `POLLHUP` and `EPIPE` on writes.

Messages carry descriptors with `SCM_RIGHTS` control messages (`CMSG_*` macros, up to 32 per message): any open descriptor can be passed, such as a `memfd_create` buffer, a pipe or another socket. The receiver gets new descriptor numbers for the same objects, each with its own file position. On a stream, descriptors arrive with the bytes they were sent with: a read stops before data that carries descriptors. Descriptors that do not fit in the receiver's control buffer are closed and `MSG_CTRUNC` is set, and those never received are closed with the socket. `getsockopt(SO_PEERCRED)` gives the process, user and group at the other end: the client for an accepted connection, the server for a connecting one. `sendmsg`/`recvmsg` also gather and scatter on TCP and UDP sockets. Limits: the console descriptors 0–2 cannot be passed, and a socket that is sent over itself and never received stays open. `/USR/BIN/TESTS/UNIXTEST.BIN` checks these rules.

## Pseudo-terminals

A pseudo-terminal lets a program, such as a terminal window, run others as if they were typing at a console. Opening `/dev/ptmx` creates one and returns its master side; `grantpt`, `unlockpt` and `ptsname` give the slave, `/dev/pts/N`, which the programs use as their terminal. `openpty`, `login_tty` and `forkpty` (`#include <pty.h>`) do these steps and start a child with the slave as its descriptors 0–2. Up to 16 ptys can be open at once.

The slave has a Linux-style line discipline, set with `tcgetattr`/`tcsetattr`. In canonical mode, the default, input is delivered a line at a time and can be edited with erase, word erase and kill; `^D` ends a line or gives end-of-file. Input is echoed, CR becomes NL on input and NL becomes CR NL on output. `cfmakeraw` turns this off, and `VMIN`/`VTIME` then set how much a read waits for. The window size is set with `TIOCSWINSZ` on the master and read with `TIOCGWINSZ`; `FIONREAD`, `tcflush`, `TIOCGPTN` and `TIOCSPTLCK` are also supported.

The first process to open the slave without `O_NOCTTY`, or one that calls `TIOCSCTTY` (as `login_tty` does), is the session leader. CykOS has no signals, so the interrupt keys stop processes instead: `^C` stops every other process using the slave with status 130 and `^\` with status 131, even one that never calls the kernel, while the leader (a shell) keeps running. Closing the last master descriptor hangs up the terminal: the processes on the slave are stopped with status 129 and its reads return end-of-file. Once every slave is closed, master reads fail with `EIO`. Limits: no job control (`^Z` is ignored), no process groups and no `/dev/tty`. `/USR/BIN/TESTS/PTYTEST.BIN` checks these rules, including a shell run through `forkpty`.

Each process has its own working directory: `chdir` in a program changes only that program and the children it starts afterwards, and the shell's directory is unchanged when the program exits.

## Graphics library

`libcykgfx` (`libcykgfx/`, `#include <cykgfx.h>`) is the 2D drawing library that the desktop and graphical programs build on. It draws into surfaces of 32-bit premultiplied-alpha pixels, laid out like the framebuffer, so a surface can be in ordinary memory, in shared memory or on the screen itself (`gfx_screen_open`). It provides:

- **Drawing:** clipping and sub-surface views, fills, gradients, alpha blending, copies (including overlapping ones, for scrolling) and nearest or bilinear scaling.
- **Shapes:** one-pixel and antialiased lines, rectangle outlines, and rounded rectangles and circles with antialiased edges.
- **Text:** PSF1 and PSF2 console fonts with their Unicode tables, UTF-8 text, and bold, underline and inverse styles. The Spleen 8x16 font is built in. All the Spleen sizes (5x8, 6x12, 8x16, 12x24, 16x32, 32x64; BSD licence) are installed in `/usr/share/fonts`.
- **Images:** PNG, JPEG (including progressive and CMYK), WebP and BMP loading through the libpng, libjpeg-turbo and libwebp ports, and PNG saving.

Colours given to drawing functions are ordinary `0xAARRGGBB` values. Functions that create something return `NULL` and set `errno`. Programs that use the library are linked for the high address layout (`toolchain/cykos-high.ld`, the default of the bundled GCC), because the image decoders do not fit in the 576 KiB of an ordinary app. On CykOS itself they build with `gcc prog.c -lcykgfx -lpng -ljpeg -lwebp -lz`; in this tree, add the program to `GFX_APP_SRCS` in the Makefile. `/USR/BIN/TESTS/GFXTEST.BIN` checks the library against exact pixel values and reference images (`tests/gfx/`, made by `make_assets.py`). `gfxtest demo [MODE] [SECONDS]` draws a sample desktop scene on the screen, and `gfxtest shot FILE.png` saves the same scene to a file.

## Window server

`cykws` (`desktop/server/`, installed as `/usr/bin/cykws.bin`) is the desktop's display server and window manager. It takes the screen and the keyboard and mouse (`/dev/input`), and draws the wallpaper, the window frames and a mouse pointer. It composes the desktop in an off-screen buffer and copies only the areas that changed to the framebuffer, so moving the pointer rewrites a few hundred pixels rather than the whole screen.

`cykws [-m MODE] [-w WALLPAPER] [-e PROGRAM [ARGS...]] [-t SECONDS] [-v]` takes these options:
- `-m`: the display mode, 4–9; the default is 6 (1024x768). If the display cannot show the mode, the server uses mode 9, the display's own size.
- `-w`: the background image; the default is `/usr/share/wallpapers/default.jpg`, made by `data/wallpapers/make_default.py`. The image is scaled and cropped to fill the screen, and a gradient is used if it cannot be loaded.
- `-e`: the session program. The server starts it once it is ready, with `CYKWS_SOCKET` set, and quits when it exits. If the program fails, the server reports its exit status once the text console is back. `startde` uses this.
- `-t`: quit after that many seconds, for tests.
- `-v`: print how much was redrawn.

Ctrl+Alt+Q quits back to the text console, and Ctrl+Alt+Backspace stops the server from the kernel if it stops responding. `-q` makes the server quit when its last client disconnects, for tests.

Programs open windows with `libcykwin` (`libcykwin/`, `#include <cykwin.h>`):

```c
cykwin_conn_t* c = cykwin_connect("hello");
cykwin_window_t* w = cykwin_window_create(c, "Hello", CYKWIN_POS_AUTO, CYKWIN_POS_AUTO, 320, 200, 0);
gfx_surface_t* s = cykwin_window_surface(w);    /* draw with libcykgfx */
gfx_clear(s, GFX_RGB(255, 255, 255));
cykwin_window_present(w, 0, 0);                  /* or just the rectangles that changed */
cykwin_event_t ev;
while (cykwin_next_event(c, &ev, -1) > 0) { /* keys, pointer, focus ... */ }
```

How it works:
- **Connection:** a client connects to the server over an AF_UNIX `SOCK_SEQPACKET` socket, `/tmp/cykws.socket` (or `$CYKWS_SOCKET`). The messages are defined in `cykwin_protocol.h`.
- **Drawing:** window contents live in memfd buffers that the server maps read-only, so pixels are never copied through the socket. Each window has two buffers. After `present()`, the next surface is the other buffer: the server has finished with it, and it already holds the last frame. A window may be translucent, and windows marked opaque are composed faster.
- **Input:** the pointer goes to the window under it, or to the window holding it while a button is down. The keyboard goes to the focused window, and key events carry the character typed (US layout). Clicking a window focuses it and raises it.
- **Clients that fail:** a client that sends a malformed request is disconnected, and a client that exits loses its windows.
- **Screen capture:** `cykwin_capture()` copies an area of the screen.

### Window management

Windows have a title bar with minimise, maximise and close buttons, a thin border and a shadow:
- **Moving and resizing:** drag the title bar to move a window, and drag its edges or corners to resize it. The pointer changes shape over the edges.
- **Maximising:** double-clicking the title bar maximises a window or restores it. A maximised window fills the screen except for docks such as the taskbar.
- **Keyboard:** Alt+Tab brings up the windows in turn, and Alt+F4 asks the focused window to close.
- **Closing:** the close button only asks the program; the program decides when to close.

The server decides a window's size. It sends a `CYKWIN_EVENT_CONFIGURE` event with the new size, and the program answers with `cykwin_window_resize()` and a `present()` at that size. The server has only one CONFIGURE outstanding per window, so a slow program does not fall behind a drag.

Programs control their windows with these flags and calls:
- **Window flags** (given to `cykwin_window_create`):
  - `CYKWIN_WINDOW_OPAQUE`: the window has no transparency.
  - `UNDECORATED`: no frame.
  - `NO_FOCUS`: the window never takes the keyboard.
  - `FIXED_SIZE`: the user cannot resize or maximise the window.
  - `DOCK`: a panel, kept above normal windows and out of their maximised area.
  - `POPUP`: a menu, on top of everything. It gets a CLOSE event when the user clicks outside it.
- **Other calls:**
  - `cykwin_window_set_size_limits`;
  - `cykwin_window_set_cursor`, with the arrow, text, hand, four resize shapes, or hidden;
  - `cykwin_window_set_state`, to maximise, minimise or restore.

Taskbars call `cykwin_subscribe()` to receive a `CYKWIN_EVENT_WINDOW_INFO` event for every window: its serial number, title and state, and when it goes away. `cykwin_window_action()` then activates, minimises or closes a window by its serial number. `cykwin_set_wallpaper()` changes the background.

Programs using it link with `-lcykwin -lcykgfx -lpng -ljpeg -lwebp -lz`. `/USR/BIN/TESTS/WINTEST.BIN` starts a private server and checks the protocol against captured pixels. `wintest input SECONDS` prints the input its two windows receive, `wintest wm SECONDS` prints the window-manager events of two decorated windows, and `wintest demo SECONDS` animates a few windows. Programs with the high address layout map memory between 0x40000000 and 0x5EFF0000; their heap ends there.

## Desktop

`startde` starts the desktop from the console; choose **Log out** in the Programs menu to return to it. To start the desktop at every login, set `start_at_boot = yes` in its settings: `AUTOEXEC.SHE` runs `startde --boot`, which does nothing otherwise.

The settings are in `/etc/cykde/session.conf`, which the Settings program also edits:

```ini
mode = 6                                   # display mode 4-9 (see Graphics)
wallpaper = /usr/share/wallpapers/default.jpg
start_at_boot = no
autostart = /usr/bin/cykterm.bin           # a program to start with the desktop; repeatable
```

### How a session runs

1. `startde` runs `cykws -e startde --session`.
2. The session part starts the `autostart` programs and then becomes the taskbar, `cykpanel`.
3. **Log out** ends the panel. The server sees its session program end and quits, and the programs still open exit when their connection closes.

CykOS has no signals, so the session ends through these exits rather than by killing anything.

### Taskbar

The taskbar is a dock along the bottom of the screen:
- **Programs menu:** lists the programs in `/etc/cykde/launcher.conf`, one `Label = command arguments` line each.
- **Window buttons:** one per window. Click a button to bring its window up, or click the active window's button to minimise it. The middle button closes the window.
- **Clock** at the right.

### Programs

Each program is in `desktop/` and installed in `/usr/bin`:
- **Terminal** (`cykterm [-g COLSxROWS] [-d DIR] [-e PROGRAM ARGS...]`): an xterm-compatible terminal (`TERM=xterm-256color`) on a pseudo-terminal, running `sh`.
  - It supports 16, 256 and 24-bit colour, the alternate screen and window titles.
  - Shift+PageUp/PageDown or the wheel scroll back through 1000 lines.
  - Dragging copies text; the middle button, Shift+Insert or Ctrl+Shift+V pastes.
  - CykShell drives the text console directly, so it cannot run in a terminal.
- **Files** (`cykfiles [DIR]`): a file manager. Double-click or Enter opens an item:
  - folders open in place;
  - images open in the image viewer;
  - `.bin` programs run;
  - other files open in the text editor.

  Its toolbar has Up, Home, New folder, Delete (press twice) and Terminal, which opens a terminal in the folder shown.
- **Text Editor** (`cykedit [FILE]`): a UTF-8 editor with selection by mouse or Shift and the clipboard keys. Ctrl+Z undoes, Ctrl+S saves, and Ctrl+O and Ctrl+N open and start a file. Enter keeps the line's indentation. Closing with unsaved changes asks for a second press.
- **Image Viewer** (`cykview [IMAGE]`): shows PNG, JPEG, WebP and BMP images, fitted to the window or zoomed with the wheel or + and -. Left and Right go through the other images in the folder, and dragging moves a zoomed image.
- **Settings** (`cyksettings`): screen resolution, wallpaper (applied at once), whether the desktop starts at login, and whether a terminal opens with it.
- **Graphics Demo** (`cykdemo`): an animated plasma, cube and balls, with the frame rate.
- **Doom** (`cykdoom`): DoomGeneric in a window that can be resized or maximised (see DoomGeneric).
- **Web Browser** (`links -g`): Links in graphics mode. With a desktop running, it opens in a window; on the text console, it takes the whole screen. `-driver cykwin` or `-driver cykos` chooses one.

The terminal runs `sh` (`/usr/bin/sh.bin`), which shows the working directory in its prompt (or `$PS1`). These command-line programs are installed for it:
- `ls [-a] [-l] [-1]`, `cat`, `head` and `tail` `[-n N]`;
- `grep [-i] [-v] [-n] [-c] [-F] PATTERN`;
- `rm [-r] [-f]`, `mkdir [-p]`, `rmdir`;
- `sleep`, `date [+FORMAT]`, `uname [-a]`, `env` and `clear`.

### Toolkit

Desktop programs are built on `cykui` (`#include <cykui.h>`, part of `libcykwin`), a small widget toolkit in the standard look. It provides:
- **Widgets:** labels, buttons, checkboxes, single-line text fields, lists with icons and a scrollbar, scrollbars, and canvases that the program draws and drives.
- **Layout:** a program places its widgets in a layout callback, which runs again whenever the window is resized.
- **Keyboard:** Tab moves between widgets.
- **Other services:** timers, a clipboard shared between the windows of one program, and `ui_spawn` for starting other programs.

`ui_run` serves all of a program's windows. To build a new desktop program in this tree, add it to `DESKTOP_PROGS` in the Makefile, with its directory in `DESKTOP_DIR_name`.

## DoomGeneric

The `doom` command builds the stock DoomGeneric sources with its upstream Makefile, using a separate CykOS platform shim, the CykOS libc, and a static i386 link. Doom runs in ring 3 with its own stack and a bounded heap backed by contiguous RAM reported by BIOS E820. Its framebuffer output uses the bitmap syscall rather than a direct VGA pointer. The shareware `DOOM1.WAD` is bundled under `/USR/SHARE/GAMES/DOOM`; the CykOS platform shim supplies that path by default. Run `doom -iwad /path/to/game.wad` to select another compatible IWAD. The Makefile drives the build (`make bin/DOOM.BIN`).

`cykdoom` (`apps/doom/doomgeneric_cykwin.c`, `make bin/CYKDOOM.BIN`) is the same game in a desktop window. It shares the sound code with `doom`. The 320x200 picture is scaled to the window at Doom's 4:3 shape, with black bars as needed; `-smooth` filters it. Keys held when the window loses focus are released, and closing the window quits the game.
