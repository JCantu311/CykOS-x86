#include <sys/file.h>
#include <errno.h>

int flock(int fd, int operation) {
    (void)fd; (void)operation;
    errno = ENOSYS;                       /* no file locking in the kernel */
    return -1;
}
