/* unixtest - checks AF_UNIX sockets: socketpair, named and abstract
 * listeners, stream/datagram/seqpacket semantics, descriptor passing
 * (SCM_RIGHTS), SO_PEERCRED, non-blocking behaviour and resource cleanup. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static int child_status(pid_t pid) {
    int status = -1;
    if (waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static socklen_t path_addr(struct sockaddr_un* a, const char* path) {
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    strcpy(a->sun_path, path);
    return (socklen_t)(sizeof(a->sun_family) + strlen(path) + 1);
}

static socklen_t abstract_addr(struct sockaddr_un* a, const char* name) {
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    memcpy(a->sun_path + 1, name, strlen(name));
    return (socklen_t)(sizeof(a->sun_family) + 1 + strlen(name));
}

static int send_fds(int sock, const char* data, int* fds, int n) {
    char control[CMSG_SPACE(sizeof(int) * 8)];
    struct iovec iov = { (void*)data, strlen(data) };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if (n) {
        m.msg_control = control;
        m.msg_controllen = CMSG_SPACE(sizeof(int) * n);
        struct cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_len = CMSG_LEN(sizeof(int) * n);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        memcpy(CMSG_DATA(c), fds, sizeof(int) * n);
    }
    return (int)sendmsg(sock, &m, 0);
}

/* Receives into buf (NUL-terminated) and up to `room` descriptors. */
static int recv_fds(int sock, char* buf, int len, int* fds, int room, int* nfds, int* flags) {
    char control[CMSG_SPACE(sizeof(int) * 8)];
    struct iovec iov = { buf, (size_t)len - 1 };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = control;
    m.msg_controllen = room ? CMSG_SPACE(sizeof(int) * room) : 0;
    int r = (int)recvmsg(sock, &m, 0);
    buf[r > 0 ? r : 0] = 0;
    *nfds = 0;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            int n = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(fds + *nfds, CMSG_DATA(c), sizeof(int) * n);
            *nfds += n;
        }
    }
    if (flags) *flags = m.msg_flags;
    return r;
}

static void pairs(void) {
    int sv[2];
    char buf[64];
    check(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair stream", errno);
    check(write(sv[0], "ping", 4) == 4 && read(sv[1], buf, sizeof(buf)) == 4 && memcmp(buf, "ping", 4) == 0,
          "bytes go one way", 0);
    check(send(sv[1], "pong", 4, 0) == 4 && recv(sv[0], buf, sizeof(buf), 0) == 4, "and back", 0);
    struct pollfd p = { sv[1], POLLIN | POLLOUT, 0 };
    check(poll(&p, 1, 0) == 1 && p.revents == POLLOUT, "poll: writable, nothing to read", p.revents);
    write(sv[0], "x", 1);
    check(poll(&p, 1, 0) == 1 && (p.revents & POLLIN), "poll: readable after a write", p.revents);
    read(sv[1], buf, 1);
    close(sv[0]);
    check(read(sv[1], buf, sizeof(buf)) == 0, "end of file after the peer closes", 0);
    check(poll(&p, 1, 0) == 1 && (p.revents & POLLHUP), "poll: POLLHUP", p.revents);
    check(write(sv[1], "x", 1) < 0 && errno == EPIPE, "writing to a closed peer is EPIPE", errno);
    close(sv[1]);

    check(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0, "socketpair datagram", errno);
    send(sv[0], "one", 3, 0);
    send(sv[0], "three", 5, 0);
    send(sv[0], "", 0, 0);
    int a = (int)recv(sv[1], buf, sizeof(buf), 0);
    int b = (int)recv(sv[1], buf, 2, MSG_TRUNC);
    int c = (int)recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT);
    check(a == 3 && b == 5 && c == 0, "datagrams keep their boundaries (MSG_TRUNC gives the length)", b);
    check(recv(sv[1], buf, sizeof(buf), MSG_DONTWAIT) < 0 && errno == EAGAIN, "empty: EAGAIN", errno);
    close(sv[0]);
    close(sv[1]);

    check(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0, "socketpair seqpacket", errno);
    send(sv[0], "ab", 2, 0);
    send(sv[0], "cde", 3, 0);
    a = (int)recv(sv[1], buf, sizeof(buf), 0);
    b = (int)recv(sv[1], buf, sizeof(buf), 0);
    close(sv[0]);
    c = (int)recv(sv[1], buf, sizeof(buf), 0);
    check(a == 2 && b == 3 && c == 0, "seqpacket: records, then end of file", a);
    close(sv[1]);
}

static void named(void) {
    struct sockaddr_un addr, got;
    socklen_t len = path_addr(&addr, "/tmp/unixtest.sock");
    unlink("/tmp/unixtest.sock");
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    check(s >= 0 && bind(s, (struct sockaddr*)&addr, len) == 0 && listen(s, 4) == 0, "bind and listen", errno);
    struct stat st;
    check(stat("/tmp/unixtest.sock", &st) == 0 && S_ISSOCK(st.st_mode), "stat shows a bound name as a socket",
          errno);
    int s2 = socket(AF_UNIX, SOCK_STREAM, 0);
    check(bind(s2, (struct sockaddr*)&addr, len) < 0 && errno == EADDRINUSE, "a second bind is EADDRINUSE", errno);
    struct sockaddr_un other;
    socklen_t olen = path_addr(&other, "/tmp/nobody.sock");
    check(connect(s2, (struct sockaddr*)&other, olen) < 0 && errno == ECONNREFUSED, "nobody listening: ECONNREFUSED",
          errno);
    close(s2);

    pid_t pid = fork();
    if (pid == 0) {
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un rel;
        chdir("/tmp");
        socklen_t rlen = path_addr(&rel, "unixtest.sock");   /* relative to the working directory */
        if (connect(c, (struct sockaddr*)&rel, rlen) != 0) _exit(1);
        if (write(c, "hello", 5) != 5) _exit(2);
        char reply[8];
        _exit(read(c, reply, sizeof(reply)) == 3 && memcmp(reply, "bye", 3) == 0 ? 0 : 3);
    }
    struct sockaddr_un peer;
    socklen_t plen = sizeof(peer);
    int conn = accept(s, (struct sockaddr*)&peer, &plen);
    char buf[16] = { 0 };
    check(conn >= 0 && read(conn, buf, sizeof(buf)) == 5 && strcmp(buf, "hello") == 0, "accept and read", conn);
    check(plen == sizeof(sa_family_t), "an unbound client has no name", (int)plen);
    struct ucred cred;
    socklen_t clen = sizeof(cred);
    check(getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0 && cred.pid == pid && clen == sizeof(cred),
          "SO_PEERCRED names the client", cred.pid);
    socklen_t glen = sizeof(got);
    check(getsockname(conn, (struct sockaddr*)&got, &glen) == 0 && got.sun_family == AF_UNIX &&
          strcasecmp(got.sun_path, "/tmp/unixtest.sock") == 0, "getsockname gives the path", (int)glen);
    write(conn, "bye", 3);
    check(child_status(pid) == 0, "the client got the reply", 0);
    close(conn);

    /* A connection waiting in the queue ends when the listener closes. */
    int waiting = socket(AF_UNIX, SOCK_STREAM, 0);
    check(connect(waiting, (struct sockaddr*)&addr, len) == 0, "connect completes before accept", errno);
    check(unlink("/tmp/unixtest.sock") == 0, "unlink releases the name", errno);
    check(stat("/tmp/unixtest.sock", &st) < 0 && errno == ENOENT, "after unlink stat finds nothing", errno);
    int late = socket(AF_UNIX, SOCK_STREAM, 0);
    check(connect(late, (struct sockaddr*)&addr, len) < 0 && errno == ECONNREFUSED, "after unlink: ECONNREFUSED",
          errno);
    close(late);
    close(s);
    check(read(waiting, buf, sizeof(buf)) == 0, "a queued connection sees end of file when the listener closes", 0);
    close(waiting);

    /* Abstract names and datagrams with a sender address. */
    socklen_t alen = abstract_addr(&addr, "unixtest-dgram");
    int d = socket(AF_UNIX, SOCK_DGRAM, 0);
    int e = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un ename;
    socklen_t elen = abstract_addr(&ename, "unixtest-sender");
    check(bind(d, (struct sockaddr*)&addr, alen) == 0 && bind(e, (struct sockaddr*)&ename, elen) == 0,
          "bind abstract names", errno);
    check(sendto(e, "dgram", 5, 0, (struct sockaddr*)&addr, alen) == 5, "sendto an abstract name", errno);
    struct sockaddr_un from;
    socklen_t flen = sizeof(from);
    int n = (int)recvfrom(d, buf, sizeof(buf), 0, (struct sockaddr*)&from, &flen);
    check(n == 5 && flen == elen && memcmp(from.sun_path, ename.sun_path, elen - 2) == 0,
          "recvfrom reports the sender", (int)flen);
    close(d);
    close(e);
}

static void passing(void) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int mfd = memfd_create("buffer", 0);
    ftruncate(mfd, 4096);
    unsigned int* mem = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    int pipefd[2];
    pipe(pipefd);
    pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        close(mfd);
        munmap(mem, 4096);
        close(pipefd[0]);
        close(pipefd[1]);
        int got[8], n;
        char text[16];
        if (recv_fds(sv[1], text, sizeof(text), got, 8, &n, 0) != 6 || n != 2 || strcmp(text, "buffer") != 0)
            _exit(1);
        unsigned int* m = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, got[0], 0);
        if (m == MAP_FAILED || m[0] != 0x1234u) _exit(2);
        m[1] = 0xABCDu;   /* the server draws into the client's buffer */
        if (write(got[1], "via pipe", 8) != 8) _exit(3);
        _exit(0);
    }
    close(sv[1]);
    mem[0] = 0x1234u;
    int fds[2] = { mfd, pipefd[1] };
    check(send_fds(sv[0], "buffer", fds, 2) == 6, "sendmsg with two descriptors", errno);
    close(pipefd[1]);   /* only the child's copy keeps the pipe open now */
    int st = child_status(pid);
    char text[16] = { 0 };
    check(st == 0 && mem[1] == 0xABCDu, "a passed memfd maps the same memory", st);
    check(read(pipefd[0], text, sizeof(text)) == 8 && strcmp(text, "via pipe") == 0, "a passed pipe works", 0);
    close(pipefd[0]);
    munmap(mem, 4096);
    close(sv[0]);

    /* Descriptors stay with their bytes; too small a control buffer truncates. */
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int two[2] = { mfd, mfd };
    write(sv[0], "a", 1);
    send_fds(sv[0], "b", two, 2);
    write(sv[0], "c", 1);
    int got[8], n, flags;
    int r1 = recv_fds(sv[1], text, sizeof(text), got, 8, &n, 0);
    int n1 = n;
    int r2 = recv_fds(sv[1], text, sizeof(text), got, 1, &n, &flags);
    check(r1 == 1 && n1 == 0 && r2 == 1 && text[0] == 'b' && n == 1 && (flags & MSG_CTRUNC),
          "descriptors arrive with their byte; MSG_CTRUNC when they do not fit", n);
    if (n == 1) close(got[0]);
    int r3 = recv_fds(sv[1], text, sizeof(text), got, 8, &n, 0);
    check(r3 == 1 && text[0] == 'c' && n == 0, "and the stream goes on", r3);
    /* Unread descriptors are closed with the socket. */
    send_fds(sv[0], "z", two, 2);
    close(sv[0]);
    close(sv[1]);
    close(mfd);
}

static void flow(void) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sv);
    static char block[4096];
    int total = 0, n;
    while ((n = (int)write(sv[0], block, sizeof(block))) > 0) total += n;
    check(n < 0 && errno == EAGAIN && total == 65536, "a full queue (64 KiB) gives EAGAIN", total);
    struct pollfd p = { sv[0], POLLOUT, 0 };
    check(poll(&p, 1, 0) == 0, "poll: not writable while full", p.revents);
    close(sv[0]);
    close(sv[1]);

    /* 1 MiB through a blocking stream from a child: waits and ring wraps. */
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pid_t pid = fork();
    if (pid == 0) {
        close(sv[0]);
        unsigned char chunk[3000];
        unsigned int value = 0;
        for (int sent = 0; sent < (1 << 20);) {
            int len = (1 << 20) - sent < (int)sizeof(chunk) ? (1 << 20) - sent : (int)sizeof(chunk);
            for (int i = 0; i < len; i++) chunk[i] = (unsigned char)(value++ * 7u);
            if (write(sv[1], chunk, len) != len) _exit(1);
            sent += len;
        }
        _exit(0);
    }
    close(sv[1]);
    unsigned char buf[5000];
    unsigned int value = 0;
    int got = 0, good = 1;
    while ((n = (int)read(sv[0], buf, sizeof(buf))) > 0) {
        for (int i = 0; i < n; i++) good &= buf[i] == (unsigned char)(value++ * 7u);
        got += n;
    }
    check(got == (1 << 20) && good && child_status(pid) == 0, "1 MiB arrives intact", got);
    close(sv[0]);
}

static void churn(void) {
    int ok = 1, i;
    struct sockaddr_un addr;
    socklen_t len = abstract_addr(&addr, "unixtest-churn");
    int listener = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    ok = bind(listener, (struct sockaddr*)&addr, len) == 0 && listen(listener, 8) == 0;
    for (i = 0; ok && i < 1000; i++) {
        int c = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        ok = c >= 0 && connect(c, (struct sockaddr*)&addr, len) == 0;
        int s = ok ? accept(listener, 0, 0) : -1;
        int fd = memfd_create("churn", 0);
        ok = ok && s >= 0 && fd >= 0 && send_fds(c, "x", &fd, 1) == 1;
        if (i % 2) {   /* every other descriptor is received, the rest die with the socket */
            int got[8], n;
            char t[4];
            ok = ok && recv_fds(s, t, sizeof(t), got, 8, &n, 0) == 1 && n == 1;
            if (n == 1) close(got[0]);
        }
        close(fd);
        close(c);
        close(s);
    }
    close(listener);
    int probe[2];
    check(ok && socketpair(AF_UNIX, SOCK_STREAM, 0, probe) == 0 && probe[0] < 10,
          "1000 connections passing descriptors leak nothing", i);
    close(probe[0]);
    close(probe[1]);
}

int main(void) {
    pairs();
    named();
    passing();
    flow();
    churn();
    printf("unixtest: %d failed\n", failures);
    return failures ? 1 : 0;
}
