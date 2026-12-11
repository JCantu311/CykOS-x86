#include <fcntl.h>
#include <stdarg.h>
#include <errno.h>
#include "syscall.h"

int fcntl(int fd, int cmd, ...) {
    int arg = 0;
    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC || cmd == F_SETFD || cmd == F_SETFL || cmd == F_ADD_SEALS) {
        va_list ap;
        va_start(ap, cmd);
        arg = va_arg(ap, int);
        va_end(ap);
    }
    if (cmd == F_DUPFD_CLOEXEC) {
        int fd2 = fcntl(fd, F_DUPFD, arg);
        if (fd2 >= 0) fcntl(fd2, F_SETFD, FD_CLOEXEC);
        return fd2;
    }
    if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW) {
        /* POSIX record locks, kept by the kernel. */
        va_list ap;
        va_start(ap, cmd);
        struct flock* lock = va_arg(ap, struct flock*);
        va_end(ap);
        int ret = __syscall3(SYS_FCNTL, fd, cmd, (int)lock);
        return ret < 0 ? __syscall_fail(ret, EBADF) : 0;
    }
    int ret = __syscall3(SYS_FCNTL, fd, cmd, arg);
    /* -EPERM is -1, which older kernel paths also use for "failed": only
     * F_ADD_SEALS returns it, and every other failure of it is explicit. */
    if (ret < 0) return __syscall_fail(ret, cmd == F_ADD_SEALS ? EPERM : EBADF);
    return ret;
}

int creat(const char* pathname, mode_t mode) {
    return open(pathname, O_CREAT | O_WRONLY | O_TRUNC, mode);
}
