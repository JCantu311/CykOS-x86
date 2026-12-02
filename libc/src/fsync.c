/* fsync/fdatasync: CykOS writes go straight to the filesystem, so there is
 * nothing to flush; only the descriptor is checked. */
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>

int fsync(int fd) {
    struct stat st;
    if (fstat(fd, &st) < 0) {
        errno = EBADF;
        return -1;
    }
    return 0;
}

int fdatasync(int fd) {
    return fsync(fd);
}
