/* tlstest - HTTPS client check for CykOS's TLS stack (wolfSSL, OpenSSL API).
 *
 *   tlstest HOST [PATH]      connect to HOST:443, verify the certificate chain
 *                            against $SSL_CERT_FILE and the host name, report
 *                            the protocol and cipher, and fetch PATH
 *   tlstest -x HOST          expect the certificate to be rejected
 *                            (e.g. expired.badssl.com, wrong.host.badssl.com)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

static int connect_tcp(const char* host, const char* port) {
    struct addrinfo hints, *res = NULL, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int r = getaddrinfo(host, port, &hints, &res);
    if (r != 0) {
        printf("cannot resolve %s: %s\n", host, gai_strerror(r));
        return -1;
    }
    int fd = -1;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) printf("cannot connect to %s:%s\n", host, port);
    return fd;
}

int main(int argc, char** argv) {
    int expect_reject = 0;
    int argi = 1;
    if (argi < argc && strcmp(argv[argi], "-x") == 0) { expect_reject = 1; argi++; }
    if (argi >= argc) {
        printf("usage: tlstest [-x] HOST [PATH]\n");
        return 2;
    }
    const char* host = argv[argi];
    const char* path = argi + 1 < argc ? argv[argi + 1] : "/";

    OPENSSL_init_ssl(0, NULL);
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) { printf("SSL_CTX_new failed\n"); return 1; }
    const char* bundle = getenv("SSL_CERT_FILE");
    if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
        printf("FAIL: no trusted certificates (SSL_CERT_FILE=%s)\n", bundle ? bundle : "(unset)");
        return 1;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

    int fd = connect_tcp(host, "443");
    if (fd < 0) return 1;

    SSL* ssl = SSL_new(ctx);
    SSL_set_tlsext_host_name(ssl, host);
    X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), host, 0);
    SSL_set_fd(ssl, fd);

    if (SSL_connect(ssl) != 1) {
        long v = SSL_get_verify_result(ssl);
        char err[160];
        ERR_error_string_n(ERR_get_error(), err, sizeof err);
        if (expect_reject && v != X509_V_OK) {
            printf("PASS: %s rejected: %s\n", host, X509_verify_cert_error_string(v));
            return 0;
        }
        printf("FAIL: handshake with %s failed: %s (verify: %s)\n", host, err,
               X509_verify_cert_error_string(v));
        return 1;
    }
    if (expect_reject) {
        printf("FAIL: %s was accepted but should have been rejected\n", host);
        return 1;
    }

    X509* cert = SSL_get_peer_certificate(ssl);
    char subject[256] = "?", issuer[256] = "?";
    if (cert) {
        X509_NAME_oneline(X509_get_subject_name(cert), subject, sizeof subject);
        X509_NAME_oneline(X509_get_issuer_name(cert), issuer, sizeof issuer);
    }
    printf("%s: %s, %s\n", host, SSL_get_version(ssl), SSL_get_cipher_name(ssl));
    printf("  subject: %s\n  issuer:  %s\n", subject, issuer);
    if (cert) X509_free(cert);

    char request[512];
    int len = snprintf(request, sizeof request,
                       "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: tlstest (CykOS)\r\nConnection: close\r\n\r\n",
                       path, host);
    if (SSL_write(ssl, request, len) != len) {
        printf("FAIL: write failed\n");
        return 1;
    }
    char buf[4096];
    long total = 0;
    char status[128] = "";
    int n;
    while ((n = SSL_read(ssl, buf, sizeof buf - 1)) > 0) {
        if (!total) {
            buf[n] = 0;
            char* eol = strstr(buf, "\r\n");
            size_t l = eol ? (size_t)(eol - buf) : (size_t)n;
            if (l >= sizeof status) l = sizeof status - 1;
            memcpy(status, buf, l);
            status[l] = 0;
        }
        total += n;
    }
    printf("  response: \"%s\", %ld bytes\n", status, total);
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(fd);
    SSL_CTX_free(ctx);
    int ok = strncmp(status, "HTTP/1.", 7) == 0;
    printf("%s\n", ok ? "PASS" : "FAIL: no HTTP response");
    return ok ? 0 : 1;
}
