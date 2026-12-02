# wolfSSL for CykOS

[wolfSSL 5.9.4](https://www.wolfssl.com/) (GPL-3.0), the TLS library behind
HTTPS on CykOS. Source: `third_party/wolfssl-5.9.4`, from the
`v5.9.4-stable` release tarball (sha256
`7256bfc89b183a75183806c7debfa203443873b0b4a562e1b80d68e01b45ac57`), with
only the library sources and headers kept. The math files for other CPUs
(`sp_arm*.c`, `sp_x86_64.c`, `sp_riscv64.c`, `sp_cortexm.c`, `sp_c64.c`) were
left out; no file was modified.

Built by `make` as `bin/libwolfssl.a`. Programs written for OpenSSL compile
against it with `$(WOLFSSL_INCLUDES)` (see the Makefile) and
`#include <openssl/ssl.h>`.

## Configuration (`user_settings.h`)

- TLS 1.2 and 1.3 client; AES-GCM and ChaCha20-Poly1305; ECDHE (P-256,
  P-384, P-521, X25519) and FFDHE; RSA (up to 4096 bits) and ECDSA
  certificates; SNI; alternate certificate chains.
- OpenSSL compatibility layer (`OPENSSL_ALL`).
- No SSL 3.0, TLS 1.0/1.1, DES, RC4, MD4, DSA or PSK.
- Portable C, single-threaded, no assembly.
- Random seed from the kernel (`getentropy`, `cykos_seed.c`).
- Like wolfSSL itself (and unlike OpenSSL), verification is on by default.

## Trust and time

- Trusted roots: `/ETC/SSL/CA-CERTIFICATES.CRT` (Mozilla's list, see
  `third_party/ca-certificates`). The shell sets `SSL_CERT_FILE` to it, which
  `SSL_CTX_set_default_verify_paths()` reads.
- Certificate dates are checked against the kernel's real-time clock
  (`time()`); the CMOS clock is assumed to hold UTC.

## Testing

`/USR/BIN/TESTS/TLSTEST.BIN HOST [PATH]` fetches `https://HOST/PATH` and
reports the protocol, cipher and certificate; `-x HOST` expects the
certificate to be rejected (e.g. `expired.badssl.com`).
