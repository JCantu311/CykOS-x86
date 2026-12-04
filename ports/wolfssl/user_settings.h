/* wolfSSL configuration for CykOS (used with -DWOLFSSL_USER_SETTINGS).
 *
 * A TLS 1.2/1.3 client with the OpenSSL compatibility layer, for Links and
 * other programs written against the OpenSSL API. Portable C only (no
 * assembly), single-threaded, seeded from the kernel's getrandom(). */
#ifndef CYKOS_WOLFSSL_USER_SETTINGS_H
#define CYKOS_WOLFSSL_USER_SETTINGS_H

/* ---- Platform ---------------------------------------------------------- */
#define SINGLE_THREADED
#define WOLFSSL_NO_ATOMICS          /* single-threaded */
#define NO_STDATOMIC_H              /* libc has no <stdatomic.h> */
#define NO_WRITEV
#define NO_WOLFSSL_DIR              /* certificates are loaded from files or memory */
#define WOLFSSL_SMALL_STACK         /* large temporaries on the heap, not the stack */
#define WOLFSSL_IGNORE_FILE_WARN    /* some .c files are #included by others */
#define WOLFSSL_GENERAL_ALIGNMENT 4
#define HAVE_GMTIME_R
#define NO_MAIN_DRIVER
/* tls13.c calls gettimeofday() without including <sys/time.h> (glibc's
 * other headers pull it in). */
#include <sys/time.h>

/* Random seed: the kernel's ChaCha20 generator (getentropy, max 256 bytes). */
int cykos_wolfssl_seed(unsigned char* output, unsigned int size);
#define CUSTOM_RAND_GENERATE_SEED cykos_wolfssl_seed
#define HAVE_HASHDRBG

/* ---- Math -------------------------------------------------------------- */
#define WOLFSSL_SP_MATH_ALL
#define WOLFSSL_HAVE_SP_RSA
#define WOLFSSL_HAVE_SP_DH
#define WOLFSSL_HAVE_SP_ECC
#define WOLFSSL_SP_4096
#define WOLFSSL_SP_384
#define WOLFSSL_SP_521
#define SP_INT_BITS 4096
#define TFM_TIMING_RESISTANT
#define ECC_TIMING_RESISTANT
#define WC_RSA_BLINDING

/* ---- Algorithms ----------------------------------------------------------- */
#define HAVE_ECC
#define ECC_SHAMIR
#define HAVE_ECC384
#define HAVE_ECC521
#define HAVE_CURVE25519
#define HAVE_ED25519
#define HAVE_AESGCM
#define GCM_TABLE_4BIT
#define HAVE_CHACHA
#define HAVE_POLY1305
#define WOLFSSL_SHA224
#define WOLFSSL_SHA384
#define WOLFSSL_SHA512
#define HAVE_HKDF
#define WC_RSA_PSS
#define HAVE_FFDHE_2048
#define HAVE_FFDHE_3072

#define NO_DSA
#define NO_RC4
#define NO_MD4
#define NO_DES3
#define NO_PSK
#define NO_OLD_TLS                  /* no SSL 3.0, TLS 1.0, TLS 1.1 */

/* ---- TLS ------------------------------------------------------------------ */
#define WOLFSSL_TLS13
#define HAVE_TLS_EXTENSIONS
#define HAVE_SUPPORTED_CURVES
#define HAVE_SNI
#define HAVE_EXTENDED_MASTER
#define HAVE_ENCRYPT_THEN_MAC
#define HAVE_SESSION_TICKET
#define WOLFSSL_ALT_CERT_CHAINS     /* accept chains that reach a root by an alternate path */
#define NO_WOLFSSL_SERVER           /* client only */
#define SMALL_SESSION_CACHE

/* ---- OpenSSL compatibility ------------------------------------------------ */
#define OPENSSL_ALL
#define OPENSSL_EXTRA
#define HAVE_EX_DATA
#define WOLFSSL_CERT_EXT
#define SESSION_CERTS               /* keep the peer chain (SSL_get_peer_cert_chain) */
#define KEEP_PEER_CERT
#define HAVE_CRL                    /* certificate revocation lists (wget --crl-file, curl --crlfile) */

#endif
