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
to `toolchain/root/usr` and then included in the ext2 image.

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

## Host-side user application sysroot

`toolchain/build.sh` is a separate helper that builds libc objects and headers
under `build/cykos-sysroot` using an installed host cross-compiler (or host
`gcc -m32`). It does not build or install the in-image GCC/Binutils bundle.
The Makefile remains the supported entry point for building the complete OS
and its bundled applications.
