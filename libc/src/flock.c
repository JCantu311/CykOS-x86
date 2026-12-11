#include <sys/file.h>
#include <errno.h>
#include "syscall.h"

int flock(int fd, int operation) {
    int ret = __syscall2(SYS_FLOCK, fd, operation);
    return ret < 0 ? __syscall_fail(ret, EBADF) : 0;
}
