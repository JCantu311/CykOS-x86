# curl for CykOS

[curl 8.23.0](https://curl.se/) by Daniel Stenberg and contributors, under
the curl licence (MIT-style, `third_party/curl-8.23.0/COPYING`). Source:
`third_party/curl-8.23.0`, from `curl-8.23.0.tar.xz` (sha256
`8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5`, GPG
signature by Daniel Stenberg checked). Only `include/`, `lib/`, `src/` and
the licence and release notes are kept; the sources are **unmodified**.

`make` builds `bin/libcurl.a` and `bin/CURL.BIN` (installed as
`/USR/BIN/CURL.BIN`), a high-address static program linked with wolfSSL,
zlib, Brotli and Zstandard.

    curl -V
    curl -sI https://example.com/
    curl -L -O https://host/file.tar.gz
    curl --compressed https://host/
    curl -d name=value https://host/form
    curl ftp://ftp.gnu.org/

## Files

- `curl_config.h` - hand-written configuration in place of configure's
  `curl_config.h`. Each `HAVE_` entry was checked against `libc/include` and
  `bin/libc.a`.
- `wolfssl/options.h` - curl includes `<wolfssl/options.h>`; the CykOS
  wolfSSL build uses `ports/wolfssl/user_settings.h` instead, so this file
  only selects it.

## Configuration notes

- TLS: wolfSSL through curl's native wolfSSL backend (`vtls/wolfssl.c`).
  Certificates are verified against `/ETC/SSL/CA-CERTIFICATES.CRT`
  (`CURL_CA_BUNDLE`); `-k` turns verification off as usual. `--crlfile`
  works (wolfSSL is built with `HAVE_CRL`).
- Content encodings: gzip, deflate, br and zstd (`--compressed`).
- Left out: LDAP/LDAPS, Kerberos and SPNEGO (no libraries), HTTP/2 and
  HTTP/3 (no nghttp2/ngtcp2), SSH (no libssh), IDN, and the alarm()-based
  DNS timeout (the C library has no `sigsetjmp`). DNS resolution is
  synchronous.
- `CURL_DISABLE_SOCKETPAIR`: curl uses a pipe for its internal wakeup
  channel.
- Sizes: `long` and `off_t` are 32-bit, `curl_off_t` is 64-bit, so large
  transfers and `-C -` offsets are fine in curl itself, but files over 2 GiB
  cannot be written to the CykOS filesystem.

## Licensing

curl itself is MIT-style. `CURL.BIN` and `libcurl.a` used together with
wolfSSL (GPL-3.0) form a combined work that is distributed under the GPL-3.0.

## Tested (in QEMU)

`-V`, HEAD and GET over HTTP and HTTPS, gzip and Brotli decoding, `-L`
redirect chains, FTP listings and downloads, form POSTs, a 5 MB `-O`
download (checksum matched), and rejection of `expired.badssl.com` with
error 60.
