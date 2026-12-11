/* ftruncate/truncate: set a file's size (growing leaves zeroes). */
#include <errno.h>
#include <unistd.h>
#include "syscall.h"

int ftruncate(int fd, off_t length) {
    int ret = __syscall2(SYS_FTRUNCATE, fd, (int)length);
    /* Every failure but a sealed memfd's -EPERM (-1) has an explicit code. */
    return ret < 0 ? __syscall_fail(ret, EPERM) : 0;
}

int truncate(const char* path, off_t length) {
    int ret = __syscall2(SYS_TRUNCATE, (int)path, (int)length);
    return ret < 0 ? __syscall_fail(ret, EIO) : 0;
}
