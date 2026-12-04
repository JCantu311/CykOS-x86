/* nettest - self-checking tests for the CykOS network stack.
 *
 * Loopback tests (always): address conversion, name lookup of localhost,
 * TCP connect/accept with non-blocking connect and poll(), a 200 KiB
 * transfer in both directions, orderly shutdown, connection refused, UDP
 * send/receive, ICMP port unreachable on connected UDP, and select().
 * With -n it also resolves example.com and fetches it over the network. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

static int g_fail;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", name, ok || !detail ? "" : ": ", ok || !detail ? "" : detail);
    if (!ok) g_fail++;
}

static int set_nonblock(int fd) {
    return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static void test_addresses(void) {
    struct in_addr a;
    char buf[INET_ADDRSTRLEN];
    check("inet_pton/inet_ntop round trip",
          inet_pton(AF_INET, "192.168.1.20", &a) == 1 &&
          strcmp(inet_ntop(AF_INET, &a, buf, sizeof(buf)), "192.168.1.20") == 0, buf);
    check("inet_addr", inet_addr("10.0.2.15") == htonl(0x0A00020F), 0);
    check("inet_pton rejects junk", inet_pton(AF_INET, "1.2.3", &a) == 0, 0);

    struct addrinfo hints, *res = 0;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo("localhost", "http", &hints, &res);
    int ok = g == 0 && res && ((struct sockaddr_in*)res->ai_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK) &&
             ntohs(((struct sockaddr_in*)res->ai_addr)->sin_port) == 80;
    check("getaddrinfo(localhost, http)", ok, gai_strerror(g));
    if (res) freeaddrinfo(res);
    struct hostent* he = gethostbyname("127.0.0.1");
    check("gethostbyname(127.0.0.1)", he && he->h_length == 4, 0);
}

static void test_tcp(void) {
    char detail[128];
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    int ok = ls >= 0 && bind(ls, (struct sockaddr*)&sa, sizeof(sa)) == 0 && listen(ls, 4) == 0;
    socklen_t sl = sizeof(sa);
    ok = ok && getsockname(ls, (struct sockaddr*)&sa, &sl) == 0 && sa.sin_port != 0;
    check("tcp listen on ephemeral port", ok, strerror(errno));
    if (!ok) return;

    int c = socket(AF_INET, SOCK_STREAM, 0);
    set_nonblock(c);
    int r = connect(c, (struct sockaddr*)&sa, sizeof(sa));
    check("non-blocking connect returns EINPROGRESS", r < 0 && errno == EINPROGRESS, strerror(errno));

    struct pollfd p[2] = { { c, POLLOUT, 0 }, { ls, POLLIN, 0 } };
    int ready = 0;
    for (int i = 0; i < 20 && ready < 2; i++) {
        ready = poll(p, 2, 100);
    }
    check("poll: connect writable and listener readable",
          (p[0].revents & POLLOUT) && (p[1].revents & POLLIN), 0);
    int err = -1;
    socklen_t el = sizeof(err);
    getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &el);
    check("SO_ERROR is 0 after connect", err == 0, strerror(err));

    struct sockaddr_in peer;
    socklen_t pl = sizeof(peer);
    int s = accept(ls, (struct sockaddr*)&peer, &pl);
    check("accept", s >= 0 && peer.sin_addr.s_addr == htonl(INADDR_LOOPBACK), strerror(errno));
    if (s < 0) { close(c); close(ls); return; }
    set_nonblock(s);

    /* 200 KiB client -> server, interleaved because both ends are ours. */
    const size_t total = 200 * 1024;
    size_t sent = 0, got = 0;
    int mismatch = 0;
    unsigned char out[4096], in[4096];
    for (int iter = 0; iter < 200000 && got < total; iter++) {
        if (sent < total) {
            size_t n = total - sent < sizeof(out) ? total - sent : sizeof(out);
            for (size_t i = 0; i < n; i++) out[i] = (unsigned char)((sent + i) * 7u);
            ssize_t w = send(c, out, n, 0);
            if (w > 0) sent += (size_t)w;
            else if (w < 0 && errno != EAGAIN) break;
        }
        ssize_t rd = recv(s, in, sizeof(in), 0);
        if (rd > 0) {
            for (ssize_t i = 0; i < rd; i++) if (in[i] != (unsigned char)((got + (size_t)i) * 7u)) mismatch = 1;
            got += (size_t)rd;
        } else if (rd < 0 && errno != EAGAIN) break;
        else if (rd < 0) { struct pollfd q = { s, POLLIN, 0 }; poll(&q, 1, 5); }
    }
    snprintf(detail, sizeof(detail), "sent %u received %u", (unsigned int)sent, (unsigned int)got);
    check("tcp 200 KiB transfer intact", got == total && !mismatch, detail);

    /* Server replies and half-closes; client sees the data then EOF. */
    fcntl(c, F_SETFL, fcntl(c, F_GETFL) & ~O_NONBLOCK);
    const char* msg = "hello from the server";
    send(s, msg, strlen(msg), 0);
    shutdown(s, SHUT_WR);
    char reply[64];
    size_t rl = 0;
    ssize_t n;
    while ((n = recv(c, reply + rl, sizeof(reply) - 1 - rl, 0)) > 0) rl += (size_t)n;
    reply[rl] = '\0';
    check("reply then EOF after shutdown(SHUT_WR)", n == 0 && strcmp(reply, msg) == 0, reply);

    close(c);
    char tmp[8];
    int eof = 0;
    for (int i = 0; i < 100; i++) {
        ssize_t x = recv(s, tmp, sizeof(tmp), 0);
        if (x == 0) { eof = 1; break; }
        struct pollfd q = { s, POLLIN, 0 };
        poll(&q, 1, 10);
    }
    check("server sees EOF after client close", eof, 0);
    close(s);
    close(ls);

    /* Connection refused on a port nobody listens on. */
    int c2 = socket(AF_INET, SOCK_STREAM, 0);
    sa.sin_port = htons(9);
    r = connect(c2, (struct sockaddr*)&sa, sizeof(sa));
    check("connect to closed port: ECONNREFUSED", r < 0 && errno == ECONNREFUSED, strerror(errno));
    close(c2);
}

static void test_udp(void) {
    int a = socket(AF_INET, SOCK_DGRAM, 0);
    int b = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa, sb, from;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sb = sa;
    socklen_t l = sizeof(sa);
    int ok = bind(a, (struct sockaddr*)&sa, sizeof(sa)) == 0 && bind(b, (struct sockaddr*)&sb, sizeof(sb)) == 0 &&
             getsockname(a, (struct sockaddr*)&sa, &l) == 0 && getsockname(b, (struct sockaddr*)&sb, &l) == 0;
    check("udp bind", ok, strerror(errno));
    const char* m = "datagram!";
    ssize_t w = sendto(a, m, strlen(m), 0, (struct sockaddr*)&sb, sizeof(sb));
    char buf[32];
    socklen_t fl = sizeof(from);
    ssize_t r = recvfrom(b, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
    check("udp sendto/recvfrom", w == (ssize_t)strlen(m) && r == w && memcmp(buf, m, (size_t)r) == 0 &&
          from.sin_port == sa.sin_port, 0);

    /* sendmsg/recvmsg gather and scatter through iovecs. */
    struct iovec out[2] = { { (void*)"scatter-", 8 }, { (void*)"gather", 6 } };
    struct msghdr mo;
    memset(&mo, 0, sizeof(mo));
    mo.msg_name = &sb;
    mo.msg_namelen = sizeof(sb);
    mo.msg_iov = out;
    mo.msg_iovlen = 2;
    char p1[5], p2[16];
    memset(p2, 0, sizeof(p2));
    struct iovec in[2] = { { p1, sizeof(p1) }, { p2, sizeof(p2) - 1 } };
    struct msghdr mi;
    memset(&mi, 0, sizeof(mi));
    mi.msg_name = &from;
    mi.msg_namelen = sizeof(from);
    mi.msg_iov = in;
    mi.msg_iovlen = 2;
    w = sendmsg(a, &mo, 0);
    r = recvmsg(b, &mi, 0);
    check("udp sendmsg/recvmsg with iovecs", w == 14 && r == 14 && memcmp(p1, "scatt", 5) == 0 &&
          strcmp(p2, "er-gather") == 0 && from.sin_port == sa.sin_port, 0);

    /* select() sees a pending datagram. */
    sendto(a, m, 3, 0, (struct sockaddr*)&sb, sizeof(sb));
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(b, &rf);
    struct timeval tv = { 1, 0 };
    int sr = select(b + 1, &rf, 0, 0, &tv);
    check("select() reports readable udp socket", sr == 1 && FD_ISSET(b, &rf), 0);
    recv(b, buf, sizeof(buf), 0);
    close(b);

    /* Connected UDP to a closed port: the ICMP error surfaces as ECONNREFUSED. */
    struct sockaddr_in dead = sb;
    connect(a, (struct sockaddr*)&dead, sizeof(dead));
    send(a, m, 3, 0);
    struct pollfd q = { a, POLLIN, 0 };
    poll(&q, 1, 200);
    set_nonblock(a);
    r = recv(a, buf, sizeof(buf), 0);
    check("udp port unreachable -> ECONNREFUSED", r < 0 && errno == ECONNREFUSED, strerror(errno));
    close(a);
}

static void test_network(void) {
    struct hostent* he = gethostbyname("example.com");
    check("DNS lookup of example.com", he != 0, hstrerror(h_errno));
    if (!he) return;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(80);
    memcpy(&sa.sin_addr, he->h_addr, 4);
    int ok = connect(fd, (struct sockaddr*)&sa, sizeof(sa)) == 0;
    check("TCP connect to example.com:80", ok, strerror(errno));
    if (ok) {
        const char* req = "HEAD / HTTP/1.0\r\nHost: example.com\r\n\r\n";
        send(fd, req, strlen(req), 0);
        char buf[256];
        ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_WAITALL);
        if (n < 0) n = 0;
        buf[n] = '\0';
        check("HTTP response from example.com", strncmp(buf, "HTTP/1.", 7) == 0, buf);
    }
    close(fd);
}

int main(int argc, char** argv) {
    test_addresses();
    test_tcp();
    test_udp();
    if (argc > 1 && strcmp(argv[1], "-n") == 0) test_network();
    printf("%s: %d failure(s)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
