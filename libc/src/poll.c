#include <poll.h>
#include <errno.h>
#include "syscall.h"

#define SYS_POLL 232

int poll(struct pollfd* fds, nfds_t nfds, int timeout_ms) {
    int r = __syscall3(SYS_POLL, (int)fds, (int)nfds, timeout_ms);
    if (r < 0) {
        errno = -r;
        return -1;
    }
    return r;
}
