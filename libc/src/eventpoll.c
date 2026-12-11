/* eventfd and epoll: thin wrappers over the Linux-numbered syscalls. */
#include <sys/eventfd.h>
#include <sys/epoll.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include "syscall.h"

int eventfd(unsigned int initval, int flags) {
    int r = __syscall2(SYS_EVENTFD2, (int)initval, flags);
    return r < 0 ? __syscall_fail(r, EINVAL) : r;
}

int eventfd_read(int fd, eventfd_t* value) {
    return read(fd, value, sizeof(*value)) == (ssize_t)sizeof(*value) ? 0 : -1;
}

int eventfd_write(int fd, eventfd_t value) {
    return write(fd, &value, sizeof(value)) == (ssize_t)sizeof(value) ? 0 : -1;
}

int epoll_create(int size) {
    int r = __syscall1(SYS_EPOLL_CREATE, size);
    return r < 0 ? __syscall_fail(r, EINVAL) : r;
}

int epoll_create1(int flags) {
    int r = __syscall1(SYS_EPOLL_CREATE1, flags);
    return r < 0 ? __syscall_fail(r, EINVAL) : r;
}

int epoll_ctl(int epfd, int op, int fd, struct epoll_event* event) {
    int r = __syscall4(SYS_EPOLL_CTL, epfd, op, fd, (int)event);
    return r < 0 ? __syscall_fail(r, EINVAL) : r;
}

int epoll_wait(int epfd, struct epoll_event* events, int maxevents, int timeout) {
    int r = __syscall4(SYS_EPOLL_WAIT, epfd, (int)events, maxevents, timeout);
    return r < 0 ? __syscall_fail(r, EINVAL) : r;
}

/* Not atomic against a signal arriving between the mask changes, which the
 * kernel's pselect-style calls would need; adequate for event loops that
 * block signals around the wait. */
int epoll_pwait(int epfd, struct epoll_event* events, int maxevents, int timeout,
                const sigset_t* sigmask) {
    sigset_t old;
    if (sigmask && pthread_sigmask(SIG_SETMASK, sigmask, &old) != 0) return -1;
    int r = epoll_wait(epfd, events, maxevents, timeout);
    if (sigmask) {
        int saved = errno;
        pthread_sigmask(SIG_SETMASK, &old, 0);
        errno = saved;
    }
    return r;
}
