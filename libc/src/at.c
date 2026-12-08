/* The *at() functions. CykOS does not record the paths of open directory
 * descriptors, so these resolve paths against the working directory
 * (AT_FDCWD) or take absolute paths; a relative path against another
 * descriptor fails with ENOTSUP. */
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static int usable(int dirfd, const char* path) {
    if (!path) { errno = EFAULT; return 0; }
    if (path[0] == '/' || dirfd == AT_FDCWD) return 1;
    errno = dirfd < 0 ? EBADF : ENOTSUP;
    return 0;
}

int openat(int dirfd, const char* path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    if (!usable(dirfd, path)) return -1;
    return open(path, flags, mode);
}

int fstatat(int dirfd, const char* path, struct stat* buf, int flags) {
    if (!usable(dirfd, path)) return -1;
    return (flags & AT_SYMLINK_NOFOLLOW) ? lstat(path, buf) : stat(path, buf);
}

int faccessat(int dirfd, const char* path, int mode, int flags) {
    (void)flags;
    if (!usable(dirfd, path)) return -1;
    return access(path, mode);
}

int mkdirat(int dirfd, const char* path, mode_t mode) {
    if (!usable(dirfd, path)) return -1;
    return mkdir(path, mode);
}

int fchmodat(int dirfd, const char* path, mode_t mode, int flags) {
    (void)flags;
    if (!usable(dirfd, path)) return -1;
    return chmod(path, mode);
}

int unlinkat(int dirfd, const char* path, int flags) {
    if (!usable(dirfd, path)) return -1;
    return (flags & AT_REMOVEDIR) ? rmdir(path) : unlink(path);
}

ssize_t readlinkat(int dirfd, const char* path, char* buf, size_t bufsiz) {
    if (!usable(dirfd, path)) return -1;
    return readlink(path, buf, bufsiz);
}

int renameat(int olddirfd, const char* oldpath, int newdirfd, const char* newpath) {
    if (!usable(olddirfd, oldpath) || !usable(newdirfd, newpath)) return -1;
    return rename(oldpath, newpath);
}
