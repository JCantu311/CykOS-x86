# GNU make for CykOS

[GNU make 4.4.1](https://www.gnu.org/software/make/), GPL-3.0-or-later.
Source: `third_party/make-4.4.1`, the unmodified `make-4.4.1.tar.gz` (sha256
`dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3`).

Built by the main Makefile as `bin/MAKE.BIN` (installed as `/USR/BIN/MAKE.BIN`,
run as `make`). With the bundled GCC and Binutils it builds C programs inside
CykOS:

    make                  build the first target of ./Makefile
    make -C DIR TARGET    in another directory
    make -j2              run two recipes at once

## Files

- `config.h` - generated once by make's `configure`, run on the build host with
  the CykOS cross compiler wrapper (the command is in the file), then reviewed.
  The CykOS settings configure cannot detect are in the block at its end:
  - `POSIX`: CykOS's `<unistd.h>` does not define `_POSIX_VERSION`.
  - `NO_OUTPUT_SYNC`: `--output-sync` needs `fcntl()` record locks, which the
    kernel does not have.
  - `GCC_IS_NATIVE`: the built-in rules use `CC=gcc`; there is no `cc`.
- `include/glob.h`, `include/fnmatch.h` - make's own `lib/glob.in.h` and
  `lib/fnmatch.in.h`, which configure would copy into the build directory.

The sources are compiled with `-std=gnu17`: make declares functions the old
way (`char *getenv ();`), which C23, the host compiler's default, reads as
taking no arguments.

## Recipes and the shell

Recipes run with `/bin/sh` (the image installs `SH.BIN` there as well), a
POSIX shell with `if`, `for`, `while`, `case`, functions, `$(...)`,
`$((...))`, here-documents and the rest of the POSIX language (see
`src/user/sh.rs`), so recipes with shell control structures work. A recipe
line without shell syntax is run directly by make, which searches `PATH`
without adding `.BIN`: the programs it runs that way need plain names, like
the toolchain's `/usr/bin/GCC`. For the commands most often run like this,
`echo`, `printf`, `test`, `[`, `true`, `false` and `pwd` are installed in
`/USR/BIN` under their plain names as copies of `sh`, which runs its builtin
of the same name.

`$(shell ...)` and `include` work; `load` (dynamic objects) and Guile are not
built.
