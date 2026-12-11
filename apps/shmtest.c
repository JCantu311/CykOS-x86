/* shmtest - checks shared memory: shm_open/shm_unlink, memfd_create,
 * mmap(MAP_SHARED) of objects and of anonymous memory, fork sharing, and
 * that objects are freed when nothing uses them any more. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void check(int ok, const char* what, int value) {
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", what, value);
    if (!ok) failures++;
}

static int child_status(pid_t pid) {
    int status = -1;
    if (waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#define BIG (3u * 1024u * 1024u)   /* a 1024x768 32-bit window */

static void named_objects(void) {
    shm_unlink("/shmtest");
    int fd = shm_open("/shmtest", O_RDWR | O_CREAT | O_EXCL, 0600);
    check(fd >= 0, "shm_open creates an object", fd);
    if (fd < 0) return;
    int again = shm_open("/shmtest", O_RDWR | O_CREAT | O_EXCL, 0600);
    check(again < 0 && errno == EEXIST, "O_EXCL on an existing object is EEXIST", errno);
    struct stat st;
    check(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0, "a new object is empty",
          (int)st.st_size);
    void* none = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check(none == MAP_FAILED && errno == ENXIO, "mapping past the end is ENXIO", errno);

    check(ftruncate(fd, BIG) == 0, "ftruncate sizes it", errno);
    unsigned int* a = mmap(0, BIG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(a != MAP_FAILED, "mmap MAP_SHARED", a == MAP_FAILED ? errno : 0);
    if (a == MAP_FAILED) return;
    check(a[0] == 0 && a[BIG / 4 - 1] == 0, "new pages are zero", (int)a[0]);
    for (unsigned int i = 0; i < BIG / 4; i += 1024) a[i] = i ^ 0x5A5A5A5Au;

    int ro = shm_open("shmtest", O_RDONLY, 0);
    check(ro >= 0, "a second open finds it (with or without the slash)", ro);
    void* bad = mmap(0, BIG, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0);
    check(bad == MAP_FAILED && errno == EACCES, "writable map of a read-only descriptor is EACCES", errno);
    unsigned int* b = mmap(0, BIG, PROT_READ, MAP_SHARED, ro, 0);
    int same = b != MAP_FAILED && b != a;
    for (unsigned int i = 0; same && i < BIG / 4; i += 1024) same = b[i] == (i ^ 0x5A5A5A5Au);
    check(same, "a second mapping sees the same memory", 0);

    /* A forked child writes through its inherited mapping. */
    pid_t pid = fork();
    if (pid == 0) {
        a[1] = 0xC0FFEEu;
        _exit(b[1] == 0xC0FFEEu ? 0 : 1);
    }
    check(child_status(pid) == 0 && a[1] == 0xC0FFEEu, "a forked child shares the mapping", (int)a[1]);

    /* A child writing to the read-only mapping is stopped. */
    pid = fork();
    if (pid == 0) {
        b[2] = 1;
        _exit(0);
    }
    int status = -1;
    waitpid(pid, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 142 && a[2] == 0,
          "a read-only mapping cannot be written", WIFEXITED(status) ? WEXITSTATUS(status) : -1);

    /* read/write/lseek on the descriptor reach the same memory. */
    check(lseek(fd, 8, SEEK_SET) == 8 && write(fd, "hello", 5) == 5 &&
          memcmp((char*)a + 8, "hello", 5) == 0, "write() lands in the mapping", 0);
    char text[6] = { 0 };
    a[1] = 0x64636261u;   /* "abcd" */
    check(lseek(fd, 4, SEEK_SET) == 4 && read(ro, text, 0) == 0 && pread(fd, text, 4, 4) == 4 &&
          memcmp(text, "abcd", 4) == 0, "read() sees stores to the mapping", text[0]);

    check(ftruncate(fd, 4096) < 0 && errno == EBUSY, "shrinking under a mapping is EBUSY", errno);

    /* Unmapping the middle keeps both ends usable. */
    check(munmap((char*)a + 4096, 8192) == 0, "munmap of the middle", errno);
    a[0] = 7;
    a[(3 * 4096) / 4] = 8;
    check(b[0] == 7 && b[(3 * 4096) / 4] == 8, "both ends stay mapped", (int)b[0]);
    munmap(a, 4096);
    munmap((char*)a + 3 * 4096, BIG - 3 * 4096);
    munmap(b, BIG);
    check(ftruncate(fd, 4096) == 0, "shrinking once unmapped", errno);
    check(ftruncate(fd, 8192) == 0 && pread(fd, text, 4, 4096) == 4 && memcmp(text, "\0\0\0\0", 4) == 0,
          "growing again reads zeroes", text[0]);
    close(ro);
    close(fd);

    fd = shm_open("/shmtest", O_RDWR, 0);
    check(fd >= 0 && pread(fd, text, 5, 8) == 5 && memcmp(text, "hello", 5) == 0,
          "the object outlives its descriptors until unlinked", fd);
    unsigned int* c = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(shm_unlink("/shmtest") == 0, "shm_unlink", errno);
    check(shm_open("/shmtest", O_RDWR, 0) < 0 && errno == ENOENT, "an unlinked name is gone", errno);
    check(c != MAP_FAILED && memcmp((char*)c + 8, "hello", 5) == 0, "its mapping still works", 0);

    /* MAP_PRIVATE of an object is a copy. */
    unsigned int* p = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (p != MAP_FAILED) p[0] = 0x1234u;
    check(p != MAP_FAILED && memcmp((char*)p + 8, "hello", 5) == 0 && c[0] != 0x1234u,
          "MAP_PRIVATE of an object is a private copy", p == MAP_FAILED ? errno : 0);
    if (p != MAP_FAILED) munmap(p, 8192);
    munmap(c, 8192);
    close(fd);
}

static void anonymous(void) {
    unsigned int* s = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    unsigned int* p = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(s != MAP_FAILED && p != MAP_FAILED, "anonymous shared and private mappings", errno);
    if (s == MAP_FAILED || p == MAP_FAILED) return;
    pid_t pid = fork();
    if (pid == 0) {
        s[100] = 42;
        p[100] = 42;
        _exit(0);
    }
    child_status(pid);
    check(s[100] == 42, "MAP_SHARED|MAP_ANONYMOUS is shared with a child", (int)s[100]);
    check(p[100] == 0, "MAP_PRIVATE|MAP_ANONYMOUS is not", (int)p[100]);
    munmap(s, 65536);
    munmap(p, 65536);

    int fd = memfd_create("shmtest", MFD_CLOEXEC);
    check(fd >= 0, "memfd_create", fd < 0 ? errno : fd);
    if (fd < 0) return;
    struct stat st;
    check(write(fd, "abc", 3) == 3 && fstat(fd, &st) == 0 && st.st_size == 3, "a memfd grows on write",
          (int)st.st_size);
    char* m = mmap(0, 3, PROT_READ, MAP_SHARED, fd, 0);
    check(m != MAP_FAILED && memcmp(m, "abc", 3) == 0, "a memfd maps", 0);
    if (m != MAP_FAILED) munmap(m, 3);
    close(fd);
}

/* memfd seals (F_ADD_SEALS), as Linux. */
static void seals(void) {
    int plain = memfd_create("unsealable", 0);
    check(plain >= 0 && fcntl(plain, F_GET_SEALS) == F_SEAL_SEAL, "a memfd without MFD_ALLOW_SEALING is sealed",
          plain >= 0 ? fcntl(plain, F_GET_SEALS) : errno);
    check(plain >= 0 && fcntl(plain, F_ADD_SEALS, F_SEAL_GROW) == -1 && errno == EPERM,
          "and takes no more seals", errno);
    if (plain >= 0) close(plain);

    int fd = memfd_create("sealed", MFD_ALLOW_SEALING);
    check(fd >= 0 && fcntl(fd, F_GET_SEALS) == 0, "MFD_ALLOW_SEALING starts with no seals", fd < 0 ? errno : 0);
    if (fd < 0) return;
    check(ftruncate(fd, 8192) == 0 && fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) == 0,
          "F_SEAL_SHRINK | F_SEAL_GROW", errno);
    check(ftruncate(fd, 4096) == -1 && errno == EPERM, "a shrink-sealed memfd does not shrink", errno);
    check(ftruncate(fd, 16384) == -1 && errno == EPERM, "a grow-sealed memfd does not grow", errno);
    /* write() fails, but with EIO: libc cannot tell the kernel's -EPERM
     * from the generic -1 some write paths still return. */
    check(lseek(fd, 8190, SEEK_SET) == 8190 && write(fd, "abcd", 4) == -1,
          "a write past the end of a grow-sealed memfd fails", 0);

    char* w = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(w != MAP_FAILED, "a writable mapping", w == MAP_FAILED ? errno : 0);
    check(fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE) == -1 && errno == EBUSY,
          "F_SEAL_WRITE waits for writable mappings to go", errno);
    if (w != MAP_FAILED) {
        w[0] = 'x';
        munmap(w, 8192);
    }
    check(fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SEAL) == 0, "F_SEAL_WRITE once they are gone", errno);
    check(lseek(fd, 0, SEEK_SET) == 0 && write(fd, "y", 1) == -1,
          "a write-sealed memfd refuses write()", 0);
    check(mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EPERM,
          "and writable mappings", errno);
    char* r = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    check(r != MAP_FAILED && r[0] == 'x', "but maps read-only, with the data written before",
          r == MAP_FAILED ? errno : r[0]);
    check(r != MAP_FAILED && mprotect(r, 4096, PROT_READ | PROT_WRITE) == -1,
          "and mprotect cannot make it writable", errno);
    if (r != MAP_FAILED) munmap(r, 4096);
    check(fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) == -1 && errno == EPERM, "F_SEAL_SEAL ends sealing", errno);
    close(fd);
}

static void dev_zero(void) {
    int fd = open("/dev/zero", O_RDWR);
    unsigned int* z = fd >= 0 ? mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    check(z != MAP_FAILED && z[0] == 0 && z[2047] == 0, "MAP_PRIVATE of /dev/zero is zeroed memory",
          z == MAP_FAILED ? errno : 0);
    if (z != MAP_FAILED) munmap(z, 8192);
    if (fd >= 0) close(fd);
}

static void regular_file(void) {
    const char* path = "/tmp/shmtest.dat";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        mkdir("/tmp", 0777);
        fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    }
    check(fd >= 0 && write(fd, "file contents", 13) == 13, "test file", fd);
    if (fd < 0) return;
    char* m = mmap(0, 100, PROT_READ, MAP_PRIVATE, fd, 0);
    check(m != MAP_FAILED && memcmp(m, "file contents", 13) == 0 && m[13] == 0,
          "MAP_PRIVATE of a regular file reads it", m == MAP_FAILED ? errno : 0);
    if (m != MAP_FAILED) munmap(m, 100);
    char* s = mmap(0, 100, PROT_READ, MAP_SHARED, fd, 0);
    check(s != MAP_FAILED && memcmp(s, "file contents", 13) == 0,
          "read-only MAP_SHARED of a regular file reads it", s == MAP_FAILED ? errno : 0);
    if (s != MAP_FAILED) munmap(s, 100);
    s = mmap(0, 100, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check(s == MAP_FAILED && errno == ENODEV, "writable MAP_SHARED of a regular file is ENODEV", errno);
    close(fd);
    unlink(path);
}

/* Objects must be freed: this churns through more memory than the machine has. */
static void churn(void) {
    int ok = 1, i;
    for (i = 0; ok && i < 300; i++) {
        int fd = memfd_create("churn", 0);
        ok = fd >= 0 && ftruncate(fd, 4u << 20) == 0;
        char* m = ok ? mmap(0, 4u << 20, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        ok = ok && m != MAP_FAILED;
        if (ok) {
            m[0] = 1;
            if (i % 10 == 0) {   /* sometimes a child holds it too, and exits first */
                pid_t pid = fork();
                if (pid == 0) _exit(m[0] == 1 ? 0 : 1);
                ok = child_status(pid) == 0;
            }
            munmap(m, 4u << 20);
        }
        if (fd >= 0) close(fd);
    }
    check(ok, "1.2 GiB of objects created and freed", i);
}

int main(void) {
    named_objects();
    anonymous();
    seals();
    dev_zero();
    regular_file();
    churn();
    printf("shmtest: %d failed\n", failures);
    return failures ? 1 : 0;
}
