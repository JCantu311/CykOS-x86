#include <sys/mman.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include "syscall.h"

/* A private mapping of a regular file: the kernel maps only anonymous memory
 * and shared memory objects, so read the file into fresh memory. */
static void* mmap_file_copy(void* addr, size_t length, int prot, int flags, int fd, off_t offset) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        errno = ENODEV;
        return MAP_FAILED;
    }
    void* p = mmap(addr, length, prot | PROT_WRITE, (flags & MAP_FIXED) | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return p;
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0 || lseek(fd, offset, SEEK_SET) != offset) {
        munmap(p, length);
        errno = EACCES;
        return MAP_FAILED;
    }
    size_t done = 0;
    while (done < length) {
        ssize_t n = read(fd, (char*)p + done, length - done);
        if (n <= 0) break;   /* the rest stays zero, as past the end of a file */
        done += (size_t)n;
    }
    lseek(fd, saved, SEEK_SET);
    return p;
}

void* mmap(void* addr, size_t length, int prot, int flags, int fd, long offset) {
    unsigned int args[6] = { (unsigned int)addr, (unsigned int)length, (unsigned int)prot,
                             (unsigned int)flags, (unsigned int)fd, (unsigned int)offset };
    if (length == 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    int res = __syscall1(SYS_MMAP_ARGS, (int)args);
    /* Regular files are mapped as copies: private mappings, and shared ones
     * that cannot be written (which then do not see later changes to the
     * file). A writable shared mapping of a file is not possible. */
    if (res == -ENODEV && !(flags & MAP_ANONYMOUS) &&
        ((flags & 3) == MAP_PRIVATE || ((flags & 3) == MAP_SHARED && !(prot & PROT_WRITE))))
        return mmap_file_copy(addr, length, prot, (flags & ~3) | MAP_PRIVATE, fd, offset);
    if (__syscall_is_error(res)) {
        errno = -res;
        return MAP_FAILED;
    }
    return (void*)res;
}

int munmap(void* addr, size_t length) {
    int res = __syscall2(SYS_MUNMAP, (int)addr, (int)length);
    if (res < 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* POSIX shared memory objects live under /dev/shm; "/name" and "name" are
 * the same object. */
static int shm_path(const char* name, char* path, size_t size) {
    if (!name) {
        errno = EINVAL;
        return -1;
    }
    if (name[0] == '/') name++;
    if (!name[0] || strchr(name, '/')) {
        errno = EINVAL;
        return -1;
    }
    if (strlen(name) + 10 > size) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(path, "/dev/shm/");
    strcat(path, name);
    return 0;
}

int shm_open(const char* name, int oflag, mode_t mode) {
    char path[64];
    if (shm_path(name, path, sizeof(path)) != 0) return -1;
    return open(path, oflag, mode);
}

int shm_unlink(const char* name) {
    char path[64];
    if (shm_path(name, path, sizeof(path)) != 0) return -1;
    return unlink(path);
}

int memfd_create(const char* name, unsigned int flags) {
    int res = __syscall2(SYS_MEMFD_CREATE, (int)(name ? name : ""), (int)flags);
    return res < 0 ? __syscall_fail(res, ENOMEM) : res;
}
