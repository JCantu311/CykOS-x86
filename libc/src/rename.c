/* rename(): the kernel moves the directory entry (SYS_RENAME). */
#include <errno.h>
#include <stdio.h>
#include "syscall.h"

int rename(const char* old_path, const char* new_path) {
    if (!old_path || !new_path) {
        errno = EINVAL;
        return -1;
    }
    int ret = __syscall2(SYS_RENAME, (int)old_path, (int)new_path);
    if (ret < 0) return __syscall_fail(ret, EIO);
    return 0;
}
