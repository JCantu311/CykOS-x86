/* BSD socket API over the CykOS socket syscalls. The kernel returns
 * -errno on failure. */
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include "syscall.h"

#define SYS_SOCKET      220
#define SYS_BIND        221
#define SYS_CONNECT     222
#define SYS_LISTEN      223
#define SYS_ACCEPT      224
#define SYS_SENDTO      225
#define SYS_RECVFROM    226
#define SYS_SHUTDOWN    227
#define SYS_SETSOCKOPT  228
#define SYS_GETSOCKOPT  229
#define SYS_GETSOCKNAME 230
#define SYS_GETPEERNAME 231

static int sock_ret(int r) {
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return r;
}

int socket(int domain, int type, int protocol) {
    return sock_ret(__syscall3(SYS_SOCKET, domain, type & ~SOCK_CLOEXEC, protocol));
}

int bind(int fd, const struct sockaddr* addr, socklen_t addrlen) {
    return sock_ret(__syscall3(SYS_BIND, fd, (int)addr, (int)addrlen));
}

int connect(int fd, const struct sockaddr* addr, socklen_t addrlen) {
    return sock_ret(__syscall3(SYS_CONNECT, fd, (int)addr, (int)addrlen));
}

int listen(int fd, int backlog) {
    return sock_ret(__syscall2(SYS_LISTEN, fd, backlog));
}

int accept(int fd, struct sockaddr* addr, socklen_t* addrlen) {
    return sock_ret(__syscall3(SYS_ACCEPT, fd, (int)addr, (int)addrlen));
}

ssize_t sendto(int fd, const void* buf, size_t len, int flags,
               const struct sockaddr* dest, socklen_t addrlen) {
    unsigned int args[6] = { (unsigned int)fd, (unsigned int)buf, (unsigned int)len,
                             (unsigned int)flags, (unsigned int)dest, (unsigned int)addrlen };
    return sock_ret(__syscall1(SYS_SENDTO, (int)args));
}

ssize_t recvfrom(int fd, void* buf, size_t len, int flags,
                 struct sockaddr* src, socklen_t* addrlen) {
    unsigned int args[6] = { (unsigned int)fd, (unsigned int)buf, (unsigned int)len,
                             (unsigned int)flags, (unsigned int)src, (unsigned int)addrlen };
    return sock_ret(__syscall1(SYS_RECVFROM, (int)args));
}

ssize_t send(int fd, const void* buf, size_t len, int flags) {
    return sendto(fd, buf, len, flags, 0, 0);
}

ssize_t recv(int fd, void* buf, size_t len, int flags) {
    if (flags & MSG_WAITALL) {
        size_t got = 0;
        while (got < len) {
            ssize_t n = recvfrom(fd, (char*)buf + got, len - got, flags & ~MSG_WAITALL, 0, 0);
            if (n < 0) return got ? (ssize_t)got : -1;
            if (n == 0) break;
            got += (size_t)n;
        }
        return (ssize_t)got;
    }
    return recvfrom(fd, buf, len, flags, 0, 0);
}

ssize_t sendmsg(int fd, const struct msghdr* msg, int flags) {
    size_t total = 0;
    for (int i = 0; i < msg->msg_iovlen; i++) total += msg->msg_iov[i].iov_len;
    char* tmp = (char*)malloc(total ? total : 1);
    if (!tmp) { errno = ENOMEM; return -1; }
    size_t off = 0;
    for (int i = 0; i < msg->msg_iovlen; i++) {
        memcpy(tmp + off, msg->msg_iov[i].iov_base, msg->msg_iov[i].iov_len);
        off += msg->msg_iov[i].iov_len;
    }
    ssize_t r = sendto(fd, tmp, total, flags, (const struct sockaddr*)msg->msg_name,
                       msg->msg_namelen);
    free(tmp);
    return r;
}

ssize_t recvmsg(int fd, struct msghdr* msg, int flags) {
    size_t total = 0;
    for (int i = 0; i < msg->msg_iovlen; i++) total += msg->msg_iov[i].iov_len;
    char* tmp = (char*)malloc(total ? total : 1);
    if (!tmp) { errno = ENOMEM; return -1; }
    socklen_t namelen = msg->msg_namelen;
    ssize_t r = recvfrom(fd, tmp, total, flags, (struct sockaddr*)msg->msg_name,
                         msg->msg_name ? &namelen : 0);
    if (r >= 0) {
        size_t off = 0;
        for (int i = 0; i < msg->msg_iovlen && off < (size_t)r; i++) {
            size_t n = msg->msg_iov[i].iov_len;
            if (n > (size_t)r - off) n = (size_t)r - off;
            memcpy(msg->msg_iov[i].iov_base, tmp + off, n);
            off += n;
        }
        msg->msg_namelen = namelen;
        msg->msg_controllen = 0;
        msg->msg_flags = 0;
    }
    free(tmp);
    return r;
}

int shutdown(int fd, int how) {
    return sock_ret(__syscall2(SYS_SHUTDOWN, fd, how));
}

int setsockopt(int fd, int level, int name, const void* value, socklen_t len) {
    unsigned int args[5] = { (unsigned int)fd, (unsigned int)level, (unsigned int)name,
                             (unsigned int)value, (unsigned int)len };
    return sock_ret(__syscall1(SYS_SETSOCKOPT, (int)args));
}

int getsockopt(int fd, int level, int name, void* value, socklen_t* len) {
    unsigned int args[5] = { (unsigned int)fd, (unsigned int)level, (unsigned int)name,
                             (unsigned int)value, (unsigned int)len };
    return sock_ret(__syscall1(SYS_GETSOCKOPT, (int)args));
}

int getsockname(int fd, struct sockaddr* addr, socklen_t* addrlen) {
    return sock_ret(__syscall3(SYS_GETSOCKNAME, fd, (int)addr, (int)addrlen));
}

int getpeername(int fd, struct sockaddr* addr, socklen_t* addrlen) {
    return sock_ret(__syscall3(SYS_GETPEERNAME, fd, (int)addr, (int)addrlen));
}

int socketpair(int domain, int type, int protocol, int sv[2]) {
    (void)domain; (void)type; (void)protocol; (void)sv;
    errno = EOPNOTSUPP;
    return -1;
}

ssize_t readv(int fd, const struct iovec* iov, int iovcnt) {
    ssize_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        ssize_t n = read(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0) return total ? total : -1;
        total += n;
        if ((size_t)n < iov[i].iov_len) break;
    }
    return total;
}

ssize_t writev(int fd, const struct iovec* iov, int iovcnt) {
    ssize_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        ssize_t n = write(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0) return total ? total : -1;
        total += n;
        if ((size_t)n < iov[i].iov_len) break;
    }
    return total;
}
