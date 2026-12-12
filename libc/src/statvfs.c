#include <sys/statvfs.h>
#include <errno.h>
#include <string.h>
#include "syscall.h"

static int fill(int ret, const cyk_statfs_t* fs, struct statvfs* buf) {
    if (ret < 0) { errno = -ret; return -1; }
    memset(buf, 0, sizeof(*buf));
    buf->f_bsize = fs->block_size;
    buf->f_frsize = fs->block_size;
    buf->f_blocks = fs->blocks;
    buf->f_bfree = fs->free_blocks;
    buf->f_bavail = fs->available;
    buf->f_files = fs->files;
    buf->f_ffree = fs->free_files;
    buf->f_favail = fs->free_files;
    buf->f_flag = ST_NOSUID | ((fs->flags & CYK_STATFS_READ_ONLY) ? ST_RDONLY : 0);
    buf->f_namemax = fs->name_max;
    return 0;
}

int statvfs(const char* path, struct statvfs* buf) {
    if (!path || !buf) { errno = EFAULT; return -1; }
    cyk_statfs_t fs;
    return fill(__syscall3(SYS_STATFS, (int)path, -1, (int)&fs), &fs, buf);
}

int fstatvfs(int fd, struct statvfs* buf) {
    if (!buf) { errno = EFAULT; return -1; }
    cyk_statfs_t fs;
    return fill(__syscall3(SYS_STATFS, 0, fd, (int)&fs), &fs, buf);
}
