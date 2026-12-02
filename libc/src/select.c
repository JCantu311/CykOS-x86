/* select() implemented with the kernel poll() syscall. */
#include <sys/select.h>
#include <poll.h>
#include <errno.h>

int select(int nfds, fd_set* readfds, fd_set* writefds,
           fd_set* exceptfds, struct timeval* timeout) {
    struct pollfd pfds[FD_SETSIZE];
    int count = 0;
    if (nfds < 0 || nfds > FD_SETSIZE) {
        errno = EINVAL;
        return -1;
    }
    for (int fd = 0; fd < nfds; fd++) {
        short ev = 0;
        if (readfds && FD_ISSET(fd, readfds)) ev |= POLLIN;
        if (writefds && FD_ISSET(fd, writefds)) ev |= POLLOUT;
        if (exceptfds && FD_ISSET(fd, exceptfds)) ev |= POLLPRI;
        if (!ev) continue;
        pfds[count].fd = fd;
        pfds[count].events = ev;
        pfds[count].revents = 0;
        count++;
    }

    int timeout_ms = -1;
    if (timeout) {
        long ms = (long)timeout->tv_sec * 1000L + timeout->tv_usec / 1000L;
        if (ms == 0 && timeout->tv_usec > 0) ms = 1;
        timeout_ms = ms < 0 ? 0 : (int)ms;
    }

    int r = poll(pfds, (nfds_t)count, timeout_ms);
    if (r < 0) return -1;

    if (readfds) FD_ZERO(readfds);
    if (writefds) FD_ZERO(writefds);
    if (exceptfds) FD_ZERO(exceptfds);
    int ready = 0;
    for (int i = 0; i < count; i++) {
        short rev = pfds[i].revents;
        if (rev & POLLNVAL) {
            errno = EBADF;
            return -1;
        }
        int fd = pfds[i].fd;
        /* Errors and hang-ups make a descriptor readable and writable so the
         * caller's next read/write reports the condition. */
        if (readfds && (pfds[i].events & POLLIN) && (rev & (POLLIN | POLLHUP | POLLERR))) {
            FD_SET(fd, readfds);
            ready++;
        }
        if (writefds && (pfds[i].events & POLLOUT) && (rev & (POLLOUT | POLLERR | POLLHUP))) {
            FD_SET(fd, writefds);
            ready++;
        }
        if (exceptfds && (pfds[i].events & POLLPRI) && (rev & POLLPRI)) {
            FD_SET(fd, exceptfds);
            ready++;
        }
    }
    if (timeout && r == 0) {
        timeout->tv_sec = 0;
        timeout->tv_usec = 0;
    }
    return ready;
}
