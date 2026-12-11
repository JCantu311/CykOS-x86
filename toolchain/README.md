# CykOS GCC and Binutils

CykOS bundles an i386 ELF toolchain in the OS image. It consists of GCC 4.6.4
and Binutils 2.42, built for the CykOS high-address 32-bit ELF environment.
Inside CykOS, the compiler driver is `/USR/BIN/GCC`; its `cc1`, assembler,
linker, and other helper programs are bundled with it. These are target
executables that run inside CykOS, not host tools for building the kernel.

## Build with the Makefile

From the repository root, use the Makefile:

```sh
make
```

The image build includes the bundled toolchain when it is missing or its
inputs have changed. To build and stage the toolchain explicitly, use:

```sh
make toolchain
```

To rebuild the OS image and its other artifacts from a clean `bin` directory:

```sh
make rebuild
```

The toolchain build script is `toolchain/build-binutils-gcc.sh`. It builds in
`${HOME}/.cache/cykos-toolchain` by default because the upstream build tools do
not handle workspace paths containing spaces. Set `CYKOS_TC_WORK` to select a
different space-free build directory. GCC and Binutils sources and prerequisites
are cached under `toolchain/src`; the staged programs and libraries are copied
to `toolchain/root/usr` and then included in the ext2 image. `toolchain/root`
and the staged sysroot `toolchain/sysroot` are build output and not committed.

The first build compiles GCC and Binutils from source and can take a while. A
libc-only change refreshes the GCC runtime programs from the configured build
tree. Changes to libc headers, the linker layout, or the compiler wrapper
require a GCC rebuild. Set `CYKOS_BUILD_TOOLCHAIN=1` when invoking the image
build to request a toolchain rebuild:

```sh
CYKOS_BUILD_TOOLCHAIN=1 make rebuild
```

## Use GCC in CykOS

The bundled compiler produces 32-bit i386 CykOS ELF programs. A small compile
check and link example are:

```sh
gcc -fsyntax-only tiny.c
gcc tiny.c -o tiny
```

`-E` preprocesses only, `-S` emits assembly, and `-c` compiles an object
without linking. Linking uses the bundled CykOS startup code and libc. GCC
invokes its helper executables (`cc1`, `as`, and `ld`) during these steps, so
the complete image toolchain must be installed for compilation to work.

GCC and its helpers use a high-address process layout with a 1 MiB stack and
heap space below the reserved mmap area. The executable's address space is
32-bit, and physical memory available to the VM still limits what a compile
can allocate. The heap uses the CykOS libc allocator, which can grow a free
tail block in place and can extend an existing allocation when adjacent heap
space is available. Runtime `--param ggc-min-*` options tune collection
thresholds; they do not remove the runtime's address-space and memory limits.
The GCC build pins its garbage collector's page size to CykOS's 4 KiB user
mapping granularity.

## The i686-cykos cross toolchain (GCC 16, C++)

`toolchain/build-cross-toolchain.sh` (or `make cross-toolchain`) builds a
modern cross toolchain that runs on the build machine: Binutils 2.45, GCC
16.2 for C and C++, and libstdc++, for the target `i686-cykos`. It installs
into `toolchain/cross` (not committed; about 1 GB) and builds in
`~/.cache/cykos-cross`. The first build takes 20-30 minutes.

    toolchain/build-cross-toolchain.sh            # everything
    toolchain/build-cross-toolchain.sh sysroot    # restage libc only
    toolchain/build-cross-toolchain.sh libstdc++  # reconfigure and rebuild libstdc++

Ports then build like on any Unix cross target:

    export PATH=$PWD/toolchain/cross/bin:$PATH
    i686-cykos-g++ -std=c++23 -O2 prog.cpp -o prog
    ./configure --host=i686-cykos ...

The target is defined by `toolchain/patches/binutils-2.45-cykos.patch` and
`toolchain/patches/gcc-16.2.0-cykos.patch`; GCC's target header is
`gcc/config/cykos.h` in the GCC patch. It gives:

- the i386 GNU/Linux ABI types (`size_t` is `unsigned int`, `wchar_t` is a
  32-bit `long int`), so objects agree with the host `gcc -m32` builds;
- static linking with `crt0.o crtbegin.o ... crtend.o`, `-lc`, and
  `cykos-high.ld` (unless the link names its own `-T` script);
- `__cykos__` and `__unix__` predefined, SSE2 code (`-march=pentium4`);
- C++ exceptions (crtbegin.o registers `.eh_frame` with the unwinder through
  `.init_array`), `__cxa_atexit` for static destructors, native `thread_local`
  (each thread's static TLS block), and the POSIX thread model: `std::thread`,
  `std::mutex` and the rest use libc's pthreads (kernel threads and futexes).
  `-pthread` is accepted and only defines `_REENTRANT`.

The sysroot (`toolchain/cross/sysroot`) holds the libc headers, `libc.a`,
`crt0.o`, the linker script, and empty `libm.a`, `libpthread.a`, `librt.a`
and `libdl.a` (libc has those functions). A change to the GCC configure line
in the script rebuilds GCC from scratch. libstdc++'s configure
records what libc offers, so rebuild it with `libstdc++` after adding libc
functions it looks for. The GCC 16.2 tarball is over GitHub's file limit and
is not committed; the script downloads it.

Sources (sha256):
- `binutils-2.45.tar.xz` `c50c0e7f9cb188980e2cc97e4537626b1672441815587f1eab69d2a1bfbef5d2`
- `gcc-16.2.0.tar.xz` `e6738e29597f733270731aa90600f37ffdc045079dfc27ec7e8192cc81085c3e`
- `autoconf-2.69.tar.xz` (to regenerate libstdc++'s configure)

## Native GCC 16 for CykOS (Canadian cross)

`toolchain/build-native-toolchain.sh` builds Binutils 2.45 and GCC 16.2 (C,
C++, libstdc++) that run on CykOS, using the cross toolchain above: built on
the build machine, hosted on and targeting `i686-cykos`. GMP 6.3.0, MPFR
4.2.2 and MPC 1.3.1 are built in-tree for CykOS. It works in
`~/.cache/cykos-native` and installs into `toolchain/native-root/usr`; when
that exists, makeext2.py puts it in the image instead of the older C-only
GCC from `toolchain/root`, and grows the image to fit; the image build then
no longer rebuilds `toolchain/root` (set `CYKOS_BUILD_TOOLCHAIN=1` to force
it). Run it with `make native-toolchain`.

Inside CykOS, `gcc`, `g++`, `as` and `ld` are in `/usr/bin`; programs link
statically with `cykos-high.ld` like cross-built ones. Using `<iostream>`,
`<format>` and `<thread>`, a C++23 file compiles in about 15 seconds under
KVM. cc1plus is about 40 MB: the kernel streams high-address executables
by segment, so they may be up to 256 MB, while low-address ones are still
read whole and capped at 32 MB. Without PCH, libstdc++ builds without
`<bits/stdc++.h>` precompiled. Archives keep their symbols but not their
debug information, which brings the tree from 171 MB to 130 MB.

Sources (sha512 in GCC's `contrib/prerequisites.sha512`):
`gmp-6.3.0.tar.bz2`, `mpfr-4.2.2.tar.bz2`, `mpc-1.3.1.tar.gz`.

## Host-side user application sysroot

`toolchain/build.sh` is a separate helper that builds libc objects and headers
under `build/cykos-sysroot` using an installed host cross-compiler (or host
`gcc -m32`). It does not build or install the in-image GCC/Binutils bundle.
The Makefile remains the supported entry point for building the complete OS
and its bundled applications.
