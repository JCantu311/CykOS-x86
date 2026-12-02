/* getrandom / getentropy: the kernel's ChaCha20 random generator. */
#include <sys/random.h>
#include <unistd.h>
#include <errno.h>
#include "syscall.h"

#define SYS_GETRANDOM 355

ssize_t getrandom(void* buffer, size_t length, unsigned int flags) {
    unsigned char* p = buffer;
    size_t done = 0;
    while (done < length) {
        size_t n = length - done > 65536 ? 65536 : length - done;
        int r = __syscall3(SYS_GETRANDOM, (int)(p + done), (int)n, (int)flags);
        if (r < 0) {
            errno = -r;
            return done ? (ssize_t)done : -1;
        }
        done += (size_t)r;
    }
    return (ssize_t)done;
}

int getentropy(void* buffer, size_t length) {
    if (length > 256) {
        errno = EIO;
        return -1;
    }
    return getrandom(buffer, length, 0) == (ssize_t)length ? 0 : -1;
}
