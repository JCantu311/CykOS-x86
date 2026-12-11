# CykOS Rust Userland Application Tooling

This directory contains CykOS user applications and their build inputs. The
repository Makefile builds the applications and packages them into the OS
image.

## Architecture

- **Freestanding Rust**: All applications are written with `#![no_std]` and `#![no_main]`.
- **Memory Layout**: Ordinary static ELF applications are linked at `0x180000` and run in 32-bit protected mode. High-address toolchain binaries use a separate layout starting at `0x04000000`.
- **Dynamic Linking**: Applications may use position-independent ELF32 shared objects. The kernel maps their load segments and resolves supported imports against its public export table at launch. Existing flat binaries remain supported.
- **Packaging**: The image builder places the shell in `/bin`, applications in `/usr/bin`, drivers and their manifest in `/boot`, aliases in `/etc`, and documentation in `/usr/share/doc`.

CYKIS is the bundled falling-block game, maintained at `apps/cykis.rs` and run from CykShell with `cykis`; `cykiswin` is its desktop version (see `apps/games/README.md`).

## Command Line Arguments (`argc`, `argv`)

The CykShell and command loader pass arguments using the standard C/Rust calling convention:

```rust
#[no_mangle]
pub extern "C" fn main(argc: isize, argv: *const *const u8) -> i32 {
    // argv[0] is the command name as invoked (e.g. "edit" or "hello")
    // argv[1] is the first argument (e.g. "README.TXT")
    // argv[argc] is NULL
    0
}
```

Or using the ergonomic helper in `apps/cykos.rs`:

```rust
let args = unsafe { cykos::Args::from_raw(argc, argv) };
if let Some(filename) = args.get(1) {
    // filename is &str
}
```

## Building Applications

To build all applications and update the disk image:

```bash
make
```

The Makefile exposes individual binary targets under `bin/` when only one
application needs rebuilding. For example:

```bash
make bin/CYKIS.BIN
```

## Running in QEMU

Start QEMU:

```bash
qemu-system-i386 -drive format=raw,file=bin/images/cykos.img
```

In CykShell:
- `hello` or `HELLO.BIN`
- `hello arg1 "quoted argument"`
- `edit README.TXT`
