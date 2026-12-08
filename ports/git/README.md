# Git for CykOS

[Git 2.56.1](https://git-scm.com/), GPL-2.0. Source: `third_party/git-2.56.1`,
the unmodified `git-2.56.1.tar.xz` (sha256
`f0b0bf89264b9bd2e1c640363e7529643989da76281600473c50745cd34a607f`).

Built with the i686-cykos cross toolchain (`make cross-toolchain`) by
`ports/git/build.sh`, which copies the sources to `bin/git/src`, runs git's
own Makefile with `config.mak`, and installs into `bin/git/stage`. The main
Makefile does this (target `bin/git/.stamp`) whenever the cross toolchain
exists, and makeext2.py adds the staged files to the image: `/usr/bin/git`,
`/usr/libexec/git-core`, `/usr/share/git-core/templates`.

## Configuration (`config.mak`)

- No Perl, Python, Tcl/Tk, gettext, gitweb or expat. Local repositories and
  the `file://`, `git://`, `ssh://`, `http://` and `https://` transports work
  (fetch, clone and push over smart HTTP; WebDAV push needs expat).
- HTTP(S) uses the image's libcurl with wolfSSL (`bin/libcurl.a` and the
  libraries it needs, copied into `bin/git/deps` by `build.sh`); certificates
  come from libcurl's default bundle, `/ETC/SSL/CA-CERTIFICATES.CRT`.
- `NO_RUST`: git's optional Rust code would need a Rust standard library
  for CykOS.
- Threads are enabled (pack-objects, index-pack and grep use them); pthreads
  live in libc, so `PTHREAD_LIBS` is empty.
- `NO_MMAP`: CykOS maps files by copying them; git reads them instead.
- `NO_SETITIMER`, `NO_UNIX_SOCKETS`, `NO_NSEC`, `NO_SYMLINK_HEAD`: the kernel
  has no interval timers or nanosecond timestamps; there are no symbolic
  links, so set `core.symlinks false` (git init detects this itself).
- `NO_REGEX`: git uses its bundled regex (libc has none yet).
- `SKIP_DASHED_BUILT_INS`: only `git` and the few dashed programs that must
  be files are installed.
- `DEFAULT_PAGER = cat`: there is no standalone `less` yet (CykShell's is a
  builtin). Set `core.pager` or `GIT_PAGER` to use another.
