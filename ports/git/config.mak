# Git build configuration for CykOS (read by git's Makefile as config.mak).
# Built with the i686-cykos cross toolchain (toolchain/build-cross-toolchain.sh)
# by ports/git/build.sh, which passes CC, AR, ZLIB_PATH and the uname_* values.

prefix = /usr
gitexecdir = libexec/git-core
template_dir = share/git-core/templates
sysconfdir = /etc
SHELL_PATH = /bin/sh

# Optional languages and tools CykOS does not have.
NO_PERL = YesPlease
NO_PYTHON = YesPlease
NO_TCLTK = YesPlease
NO_GETTEXT = YesPlease
NO_GITWEB = YesPlease
NO_EXPAT = YesPlease
NO_OPENSSL = YesPlease
NO_ICONV = YesPlease

# Git's Rust code would need a Rust standard library for CykOS.
NO_RUST = YesPlease

# HTTP(S) transports: the image's libcurl with wolfSSL (build.sh passes
# CURL_CFLAGS and CURL_LDFLAGS; there is no curl-config).
CURL_CONFIG = false

# POSIX threads are part of libc.
PTHREAD_LIBS =

# libc facilities CykOS lacks or only emulates.
NO_REGEX = YesPlease
NO_SETITIMER = YesPlease
NO_MMAP = YesPlease
NO_NSEC = YesPlease
NO_SYMLINK_HEAD = YesPlease
NO_FSMONITOR = YesPlease
NO_UNIX_SOCKETS = YesPlease
NO_INSTALL_HARDLINKS = YesPlease
NO_POSIX_GOODIES = UnfortunatelyYes
CSPRNG_METHOD = getentropy
HAVE_GETDELIM = YesPlease
HAVE_CLOCK_GETTIME = YesPlease
HAVE_CLOCK_MONOTONIC = YesPlease

# Install only the git binary and the dashed programs that must exist as
# files; every other command runs as "git <command>".
SKIP_DASHED_BUILT_INS = YesPlease

CFLAGS = -O2 -g0
LDFLAGS = -s
# CykOS has no standalone pager program yet ("less" is a CykShell builtin);
# "cat" makes git print directly. Users can still set core.pager / GIT_PAGER.
DEFAULT_PAGER = cat
