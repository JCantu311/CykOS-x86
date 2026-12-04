/* curl configuration for CykOS, written by hand in place of curl's configure
 * (see lib/curl_config-cmake.h.in upstream for the full list of switches).
 * Every HAVE_ entry was checked against libc/include and bin/libc.a. */
#ifndef CYKOS_CURL_CONFIG_H
#define CYKOS_CURL_CONFIG_H

#define CURL_OS "i586-pc-cykos"

/* ---- TLS: wolfSSL (ports/wolfssl/user_settings.h) ---- */
#define USE_WOLFSSL 1
#define HAVE_WOLFSSL_GET_PEER_CERTIFICATE 1
#define HAVE_WOLFSSL_BIO_NEW 1
#define HAVE_WOLFSSL_BIO_SET_SHUTDOWN 1
#define CURL_CA_BUNDLE "/ETC/SSL/CA-CERTIFICATES.CRT"
#define CURL_DISABLE_CA_SEARCH 1          /* no Windows-style curl-ca-bundle.crt lookup */

/* ---- Content decoding: zlib, Brotli and zstd (third_party) ---- */
#define HAVE_LIBZ 1
#define HAVE_BROTLI 1
#define HAVE_ZSTD 1

/* ---- Features left out ---- */
#define CURL_DISABLE_LDAP 1               /* no LDAP library */
#define CURL_DISABLE_LDAPS 1
#define CURL_DISABLE_KERBEROS_AUTH 1      /* no GSS-API */
#define CURL_DISABLE_NEGOTIATE_AUTH 1
#define CURL_DISABLE_SOCKETPAIR 1         /* libc socketpair() is not supported: use a pipe */
/* NTLM is not enabled (CURL_ENABLE_NTLM): it needs DES and MD4, which our
 * wolfSSL build leaves out. No IPv6 (the network stack is IPv4 only), no
 * threaded or c-ares resolver (getaddrinfo() is synchronous), no HTTP/2 or
 * HTTP/3 (no nghttp2/ngtcp2), no SSH, no IDN, no PSL, no Unix sockets. */

/* ---- Headers ---- */
#define HAVE_ARPA_INET_H 1
#define HAVE_DIRENT_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LOCALE_H 1
#define HAVE_NETDB_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NETINET_TCP_H 1
#define HAVE_POLL_H 1
#define HAVE_STDBOOL_H 1
#define HAVE_STRINGS_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_UTIME_H 1
#define HAVE_TERMIOS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_UTIME_H 1

/* ---- Types ---- */
#define HAVE_BOOL_T 1
#define HAVE_STRUCT_TIMEVAL 1
#define HAVE_STRUCT_SOCKADDR_STORAGE 1
#define HAVE_SA_FAMILY_T 1
#define HAVE_SUSECONDS_T 1
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_OFF_T 4
#define SIZEOF_LONG_LONG 8              /* also read by wolfSSL's types.h */
#define SIZEOF_CURL_OFF_T 8
#define SIZEOF_CURL_SOCKET_T 4
#define SIZEOF_SIZE_T 4
#define SIZEOF_TIME_T 4

/* ---- Functions ---- */
#define HAVE_CLOCK_GETTIME_MONOTONIC 1
#define HAVE_FCHMOD 1
#define HAVE_FCNTL 1
#define HAVE_FCNTL_O_NONBLOCK 1
#define HAVE_FREEADDRINFO 1
#define HAVE_FSEEKO 1
#define HAVE_DECL_FSEEKO 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETEUID 1
#define HAVE_GETPEERNAME 1
#define HAVE_GETRLIMIT 1
#define HAVE_GETSOCKNAME 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_GMTIME_R 1
#define HAVE_LOCALTIME_R 1
#define HAVE_OPENDIR 1
#define HAVE_PIPE 1
#define HAVE_POLL 1
#define HAVE_REALPATH 1
#define HAVE_RECV 1
#define HAVE_SEND 1
#define HAVE_SENDMSG 1
#define HAVE_SETLOCALE 1
#define HAVE_SETRLIMIT 1
#define HAVE_SIGACTION 1
#define HAVE_SIGNAL 1
#define HAVE_SOCKET 1
#define HAVE_STRCASECMP 1
#define HAVE_UTIME 1

/* Signal-based DNS timeouts need sigsetjmp(), which libc lacks: HAVE_ALARM is
 * left out so curl does not try them. */

#endif /* CYKOS_CURL_CONFIG_H */
