/* GNU Wget configuration for CykOS, written by hand in place of configure.
 * The switches below were checked against libc/include and bin/libc.a; the
 * gnulib replacement modules wget needs are listed in the Makefile
 * (WGET_GNULIB_SRCS) and declared, where libc lacks them, by the small
 * headers in ports/wget/include. */
#ifndef CYKOS_WGET_CONFIG_H
#define CYKOS_WGET_CONFIG_H

/* configure's AC_USE_SYSTEM_EXTENSIONS: gnulib (regex.h in particular)
 * declares its GNU interfaces only under _GNU_SOURCE. */
#define _GNU_SOURCE 1

#define PACKAGE "wget"
#define PACKAGE_NAME "wget"
#define PACKAGE_TARNAME "wget"
#define PACKAGE_VERSION "1.25.0"
#define PACKAGE_STRING "wget 1.25.0"
#define PACKAGE_BUGREPORT "bug-wget@gnu.org"
#define PACKAGE_URL "https://www.gnu.org/software/wget/"
#define VERSION "1.25.0"
#define OS_TYPE "cykos"
#define SYSTEM_WGETRC "/ETC/wgetrc"
#define LOCALEDIR "/USR/SHARE/LOCALE"

/* ---- Features ---- */
#define HAVE_SSL 1                 /* OpenSSL API, provided by wolfSSL */
#define HAVE_LIBSSL 1
#define HAVE_LIBZ 1                /* gzip transfer decoding, compressed WARC */
#define HAVE_HSTS 1
#define ENABLE_DIGEST 1
#define ENABLE_DEBUG 1             /* -d */
/* wolfSSL (NO_OLD_TLS) has no SSL 2 or SSL 3 client methods. */
#define OPENSSL_NO_SSL2 1
#define OPENSSL_NO_SSL3_METHOD 1

/* gnulib modules used (they select declarations in the gnulib headers). */
#define GNULIB_XALLOC 1
#define GNULIB_XALLOC_DIE 1
#define GNULIB_DIRNAME 1

/* wolfSSL offers the OpenSSL 1.1.0 API level when asked for it: wget then
 * uses TLS_client_method() and SSL_CTX_set_min_proto_version(). */
#define OPENSSL_VERSION_NUMBER 0x10100000L
/* Not enabled: IPv6 (IPv4-only network stack), IRI/IDN (no iconv or
 * libidn2), NLS, NTLM (needs MD4/DES, left out of wolfSSL), OPIE, Metalink,
 * PSL, PCRE (POSIX regex from gnulib is used), c-ares, xattr, libuuid. */

/* ---- Headers ---- */
#define HAVE_ARPA_INET_H 1
#define HAVE_FCNTL_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_PWD_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_SIGNAL_H 1
#define HAVE_STDBOOL_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1
#define HAVE_WCHAR_H 1
#define STDC_HEADERS 1

/* ---- Types and sizes ---- */
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define HAVE_DECL_H_ERRNO 1
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8
#define SIZEOF_OFF_T 4
#define SIZEOF_SHORT 2
#define SIZEOF_SIZE_T 4
#define SIZEOF_VOID_P 4

/* ---- Functions ---- */
#define HAVE_FSEEKO 1
#define HAVE_FTELLO 1
#define HAVE_ISATTY 1
#define HAVE_PATHCONF 1
#define HAVE_SYMLINK 1
#define HAVE_USLEEP 1
#define HAVE_VASPRINTF 1
#define HAVE_WCWIDTH 1
#define HAVE_DECL_STRERROR_R 0
/* Not defined: HAVE_MMAP (wget's file reader falls back to read()),
 * HAVE_SIGSETJMP/HAVE_SIGBLOCK (so no signal-based DNS timeouts),
 * HAVE_MBTOWC, HAVE_NANOSLEEP, HAVE_DRAND48, HAVE_RANDOM, HAVE_PWD_H. */

/* gnulib's <fcntl.h> provides O_BINARY, which is 0 on POSIX systems. */
#define O_BINARY 0
#define O_TEXT 0

#include "config-gnulib.h"

#endif /* CYKOS_WGET_CONFIG_H */
