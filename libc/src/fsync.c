/* fsync/fdatasync/sync: writes are cached by the kernel's filesystem and
 * reach the disk on close(); these force them out earlier. CykOS keeps one
 * write cache per filesystem, so fsync flushes every file's pending writes. */
#include <errno.h>
#include <unistd.h>
#include "syscall.h"

int fsync(int fd) {
    int ret = __syscall1(SYS_FSYNC, fd);
    if (ret < 0) return __syscall_fail(ret, EIO);
    return 0;
}

int fdatasync(int fd) {
    return fsync(fd);
}

void sync(void) {
    (void)__syscall0(SYS_SYNC);
}
