#include <utime.h>
#include <errno.h>

int utime(const char* filename, const struct utimbuf* times) {
    (void)times;
    if (!filename || !filename[0]) {
        errno = ENOENT;
        return -1;
    }
    return 0;
}

#include <sys/time.h>

int utimes(const char* path, const struct timeval times[2]) {
    (void)times;
    return utime(path, NULL);
}
