/* systest: kernel and libc regression checks. Installed to /USR/BIN/TESTS.
 * Prints one PASS/FAIL line per check and "systest: N failed" at the end. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cykos/syscall.h>
#include <errno.h>
#include <math.h>

static int g_failed;

static void check(int ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_failed++;
}

static unsigned int ticks_ms(void) {
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(SYS_GET_TICKS_MS) : "memory");
    return (unsigned int)r;
}

/* fstat must use the same struct stat layout as stat. */
static void test_fstat(void) {
    struct stat st;
    check(fstat(1, &st) == 0 && S_ISCHR(st.st_mode), "fstat(stdout) is a character device");
    int fds[2];
    check(pipe(fds) == 0 && fstat(fds[0], &st) == 0 && S_ISFIFO(st.st_mode), "fstat(pipe) is a FIFO");
    close(fds[0]);
    close(fds[1]);
    int fd = open("/TMP/SYSTEST.STA", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    write(fd, "abc", 3);
    struct stat by_path;
    int ok = fd >= 0 && fstat(fd, &st) == 0 && stat("/TMP/SYSTEST.STA", &by_path) == 0 &&
             S_ISREG(st.st_mode) && st.st_mode == by_path.st_mode && st.st_uid == by_path.st_uid &&
             st.st_size == 3;
    check(ok, "fstat(file) matches stat(path)");
    close(fd);
    unlink("/TMP/SYSTEST.STA");
}

/* Chunked writes cost time proportional to the data, and files may exceed
 * the old 1 MiB write() ceiling. */
static void test_file_writes(void) {
    const unsigned int chunk = 4096, total = 2u * 1024u * 1024u;
    unsigned char* buf = malloc(chunk);
    int fd = open("/TMP/SYSTEST.BIG", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    unsigned int start = ticks_ms();
    int ok = buf && fd >= 0;
    for (unsigned int off = 0; ok && off < total; off += chunk) {
        for (unsigned int i = 0; i < chunk; i++) buf[i] = (unsigned char)((off + i) * 13u);
        ok = write(fd, buf, chunk) == (int)chunk;
    }
    unsigned int elapsed = ticks_ms() - start;
    close(fd);
    printf("     wrote 2 MiB in 4 KiB chunks in %u ms\n", elapsed);
    check(ok, "write 2 MiB file in 4 KiB chunks");

    fd = open("/TMP/SYSTEST.BIG", O_RDONLY);
    for (unsigned int off = 0; ok && off < total; off += chunk) {
        ok = read(fd, buf, chunk) == (int)chunk;
        for (unsigned int i = 0; ok && i < chunk; i++) ok = buf[i] == (unsigned char)((off + i) * 13u);
    }
    close(fd);
    check(ok, "read back 2 MiB file intact");

    /* A forked child's memory is not identity-mapped and this buffer is not
     * aligned: DMA disks (AHCI, NVMe) must still deliver the right bytes. */
    pid_t child = fork();
    if (child == 0) {
        static unsigned char odd[64 * 1024 + 1];
        int cfd = open("/TMP/SYSTEST.BIG", O_RDONLY);
        int good = cfd >= 0 && lseek(cfd, 8192, SEEK_SET) == 8192 &&
                   read(cfd, odd + 1, 64 * 1024) == 64 * 1024;
        for (unsigned int i = 0; good && i < 64u * 1024u; i++)
            good = odd[1 + i] == (unsigned char)((8192u + i) * 13u);
        _exit(good ? 0 : 1);
    }
    int status = -1;
    check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
          WEXITSTATUS(status) == 0, "forked child reads into unaligned buffer");

    fd = open("/TMP/SYSTEST.BIG", O_WRONLY | O_APPEND);
    ok = fd >= 0 && write(fd, "tail", 4) == 4;
    close(fd);
    struct stat st;
    check(ok && stat("/TMP/SYSTEST.BIG", &st) == 0 && st.st_size == (off_t)(total + 4), "O_APPEND extends file");

    /* Writing past the end leaves a hole that reads back as zeroes. */
    fd = open("/TMP/SYSTEST.HOL", O_CREAT | O_RDWR | O_TRUNC, 0644);
    ok = fd >= 0 && write(fd, "A", 1) == 1 && lseek(fd, 5000, SEEK_SET) == 5000 && write(fd, "B", 1) == 1;
    close(fd);
    fd = open("/TMP/SYSTEST.HOL", O_RDONLY);
    unsigned char hole[5001];
    ok = ok && read(fd, hole, sizeof(hole)) == (int)sizeof(hole) && hole[0] == 'A' && hole[5000] == 'B';
    for (int i = 1; ok && i < 5000; i++) ok = hole[i] == 0;
    close(fd);
    check(ok, "sparse write reads back zeroes");
    unlink("/TMP/SYSTEST.BIG");
    unlink("/TMP/SYSTEST.HOL");
    free(buf);
}

/* Directories grow beyond their first block (about 40 entries of this size). */
static void test_directory_growth(void) {
    char path[64];
    int ok = mkdir("/TMP/SYSTDIR", 0755) == 0;
    int created = 0;
    for (int i = 0; ok && i < 150; i++) {
        snprintf(path, sizeof(path), "/TMP/SYSTDIR/FILE_NUMBER_%03d.TXT", i);
        int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        ok = fd >= 0 && write(fd, path, 8) == 8;
        if (fd >= 0) close(fd);
        if (ok) created++;
    }
    check(ok, "create 150 files in one directory");
    struct stat st;
    snprintf(path, sizeof(path), "/TMP/SYSTDIR/FILE_NUMBER_%03d.TXT", 149);
    check(stat(path, &st) == 0 && st.st_size == 8, "last created file is reachable");
    for (int i = 0; i < created; i++) {
        snprintf(path, sizeof(path), "/TMP/SYSTDIR/FILE_NUMBER_%03d.TXT", i);
        unlink(path);
    }
    rmdir("/TMP/SYSTDIR");
}

/* munmap'd ranges are reused instead of exhausting the mmap window. */
static void test_mmap_reuse(void) {
    int ok = 1;
    for (int i = 0; ok && i < 200; i++) {
        unsigned char* p = mmap(NULL, 256 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        ok = p != MAP_FAILED && p[0] == 0 && p[256 * 1024 - 1] == 0;
        if (ok) {
            p[0] = 1;
            ok = munmap(p, 256 * 1024) == 0;
        }
    }
    check(ok, "200 x mmap/munmap of 256 KiB");
    void* hinted = mmap((void*)0x1000, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(hinted != MAP_FAILED, "mmap treats an unusable address as a hint");
    if (hinted != MAP_FAILED) munmap(hinted, 4096);
}

/* A child whose parent exits without waiting for it is reaped by the system;
 * otherwise these zombies would fill the task table. */
static void test_orphans(void) {
    int ok = 1;
    for (int round = 0; ok && round < 40; round++) {
        pid_t parent = fork();
        if (parent == 0) {
            if (fork() == 0) _exit(0);   /* never waited for */
            _exit(0);
        }
        ok = parent > 0 && waitpid(parent, NULL, 0) == parent;
        usleep(2000);
    }
    check(ok, "40 orphaned grandchildren are reaped");
}

/* A forked child that faults ends alone: the parent keeps running and
 * collects the exit status 128 + the exception vector. */
static void test_child_fault(void) {
    int ok = 1;
    for (int round = 0; ok && round < 3; round++) {
        pid_t child = fork();
        if (child == 0) {
            *(volatile int*)0 = 1;   /* page fault (vector 14) */
            _exit(0);
        }
        int status = -1;
        ok = child > 0 && waitpid(child, &status, 0) == child &&
             WIFEXITED(status) && WEXITSTATUS(status) == 128 + 14;
    }
    check(ok, "a faulting child ends alone with status 142");
}

/* Each process has its own working directory: a child's chdir does not move
 * its parent, relative paths follow the caller's directory, and a child
 * starts where its parent was. */
static void test_cwd(void) {
    char start[128], here[128], child_saw[128];
    getcwd(start, sizeof(start));
    mkdir("/tmp", 0777);
    mkdir("/tmp/cwdtest", 0777);
    int fd = open("/tmp/cwdtest/marker", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
    int ok = chdir("/tmp/cwdtest/../cwdtest/.") == 0 && getcwd(here, sizeof(here)) &&
             strcasecmp(here, "/tmp/cwdtest") == 0 && access("marker", F_OK) == 0;
    int pipefd[2];
    pipe(pipefd);
    pid_t child = fork();
    if (child == 0) {
        getcwd(child_saw, sizeof(child_saw));
        write(pipefd[1], child_saw, strlen(child_saw) + 1);
        _exit(chdir("/") == 0 && access("marker", F_OK) != 0 ? 0 : 1);
    }
    int status = -1;
    waitpid(child, &status, 0);
    memset(child_saw, 0, sizeof(child_saw));
    read(pipefd[0], child_saw, sizeof(child_saw) - 1);
    close(pipefd[0]);
    close(pipefd[1]);
    ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0 && strcasecmp(child_saw, "/tmp/cwdtest") == 0 &&
         getcwd(here, sizeof(here)) && strcasecmp(here, "/tmp/cwdtest") == 0 && access("marker", F_OK) == 0;
    ok = ok && chdir("/no/such/dir") < 0 && errno == ENOENT && chdir("marker") < 0 && errno == ENOTDIR;
    check(ok, "working directories are per process");
    unlink("/tmp/cwdtest/marker");
    chdir(start);
    rmdir("/tmp/cwdtest");
}

/* Many processes can be alive at the same time. */
static void test_many_processes(void) {
    enum { COUNT = 40 };
    pid_t pids[COUNT];
    int started = 0;
    for (int i = 0; i < COUNT; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            usleep(300000);
            _exit(i & 0x7F);
        }
        if (pid < 0) break;
        pids[started++] = pid;
    }
    int ok = started == COUNT;
    for (int i = 0; i < started; i++) {
        int status = 0;
        ok = waitpid(pids[i], &status, 0) == pids[i] && WEXITSTATUS(status) == (i & 0x7F) && ok;
    }
    check(ok, "40 processes alive at once");
}

/* Each process keeps its own x87/SSE registers across preemption. */
static double spin_sum(double seed) {
    volatile double acc = seed;
    for (int i = 0; i < 3000000; i++) acc = acc * 1.0000001 + 0.5;
    return acc;
}

static void test_fpu_isolation(void) {
    double expect_parent = spin_sum(1.0);
    double expect_child = spin_sum(1000.0);
    int fds[2];
    if (pipe(fds) != 0) {
        check(0, "pipe for FPU test");
        return;
    }
    pid_t child = fork();
    if (child == 0) {
        double got = spin_sum(1000.0);
        char ok = got == expect_child;
        write(fds[1], &ok, 1);
        _exit(0);
    }
    double got = spin_sum(1.0);
    char child_ok = 0;
    read(fds[0], &child_ok, 1);
    waitpid(child, NULL, 0);
    close(fds[0]);
    close(fds[1]);
    check(child > 0 && got == expect_parent && child_ok, "FPU state survives concurrent processes");
}

static void test_malloc(void) {
    enum { SLOTS = 512 };
    static unsigned char* ptr[SLOTS];
    static unsigned int len[SLOTS];
    unsigned int seed = 12345;
    int ok = 1;
    unsigned int start = ticks_ms();
    for (int op = 0; ok && op < 50000; op++) {
        seed = seed * 1103515245u + 12345u;
        int i = (int)((seed >> 8) % SLOTS);
        if (ptr[i]) {
            for (unsigned int k = 0; ok && k < len[i]; k += 97) ok = ptr[i][k] == (unsigned char)i;
            if (seed & 0x10000) {
                free(ptr[i]);
                ptr[i] = NULL;
            } else {
                unsigned int n = 1 + (seed >> 4) % 3000;
                unsigned char* q = realloc(ptr[i], n);
                ok = q != NULL;
                if (ok) { ptr[i] = q; len[i] = n; memset(q, i, n); }
            }
        } else {
            len[i] = 1 + (seed >> 4) % ((seed & 0x20000) ? 40000u : 200u);
            ptr[i] = malloc(len[i]);
            ok = ptr[i] != NULL;
            if (ok) memset(ptr[i], i, len[i]);
        }
    }
    for (int i = 0; i < SLOTS; i++) {
        free(ptr[i]);
        ptr[i] = NULL;
    }
    printf("     50000 malloc/realloc/free operations in %u ms\n", ticks_ms() - start);
    check(ok, "malloc/realloc/free stress");
    check(calloc(0x40000000u, 8) == NULL, "calloc rejects an overflowing size");
}

static int cmp_int(const void* a, const void* b) {
    int x = *(const int*)a, y = *(const int*)b;
    return (x > y) - (x < y);
}

/* Formatted I/O and number parsing in libc. */
static void test_libc_formatting(void) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%.3f|%e|%g|%g|%a|%+08.2f|%lld|%#x|%5.1s|", 3.14159, 12345.678,
             0.0001, 1e20, 1.0, -2.5, -9000000000ll, 255, "xyz");
    check(strcmp(buf, "3.142|1.234568e+04|0.0001|1e+20|0x1p+0|-0002.50|-9000000000|0xff|    x|") == 0,
          "printf floats, flags and long long");
    snprintf(buf, sizeof(buf), "%.17g %.0f %.20f", 0.1, 2.5, 1e-10);
    check(strcmp(buf, "0.10000000000000001 2 0.00000000010000000000") == 0, "printf rounds exactly");

    char* end;
    double v = strtod("  -1.25e-3xyz", &end);
    check(v == -0.00125 && strcmp(end, "xyz") == 0 && strtod("0x1.8p1", NULL) == 3.0 &&
          strtod("2.2250738585072011e-308", NULL) == 2.2250738585072009e-308,
          "strtod parses decimal, hex and edge values");
    check(strtol("99999999999", NULL, 10) == 2147483647L && strtoull("0x10", NULL, 0) == 16u,
          "strtol saturates, strtoull detects base");

    int i = 0;
    double d = 0;
    char word[16] = "", rest[16] = "";
    int n = sscanf("  42 6.5e1 hello [abc]", "%d %lf %15s [%15[a-z]]", &i, &d, word, rest);
    check(n == 4 && i == 42 && d == 65.0 && strcmp(word, "hello") == 0 && strcmp(rest, "abc") == 0,
          "sscanf integers, floats, strings and scansets");

    enum { COUNT = 20000 };
    int* values = malloc(COUNT * sizeof(int));
    unsigned int seed = 7;
    for (int k = 0; k < COUNT; k++) values[k] = (int)((seed = seed * 1103515245u + 12345u) >> 8);
    unsigned int start = ticks_ms();
    qsort(values, COUNT, sizeof(int), cmp_int);
    unsigned int elapsed = ticks_ms() - start;
    int sorted = 1;
    for (int k = 1; k < COUNT; k++) sorted &= values[k - 1] <= values[k];
    free(values);
    printf("     qsort of %d ints in %u ms\n", COUNT, elapsed);
    check(sorted, "qsort sorts");

    int fd = open("/TMP/SYSTEST.SYN", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    check(fd >= 0 && write(fd, "x", 1) == 1 && fsync(fd) == 0 && fsync(-5) == -1,
          "fsync flushes a file and rejects a bad descriptor");
    close(fd);
    unlink("/TMP/SYSTEST.SYN");
}

/* System calls report the specific reason for a failure. */
static void test_errno(void) {
    errno = 0;
    int ok = open("/TMP/NO_SUCH_FILE", O_RDONLY) < 0 && errno == ENOENT;
    ok = ok && open("/NO_SUCH_DIR/X", O_WRONLY | O_CREAT, 0644) < 0 && errno == ENOENT;
    ok = ok && open("/TMP", O_WRONLY) < 0 && errno == EISDIR;
    ok = ok && close(57) < 0 && errno == EBADF;
    ok = ok && mkdir("/TMP", 0755) < 0 && errno == EEXIST;
    mkdir("/TMP/SYSTEST.NE", 0755);
    int fd = open("/TMP/SYSTEST.NE/F", O_CREAT | O_WRONLY, 0644);
    close(fd);
    ok = ok && rmdir("/TMP/SYSTEST.NE") < 0 && errno == ENOTEMPTY;
    ok = ok && open("/TMP/SYSTEST.NE/F", O_CREAT | O_EXCL | O_WRONLY, 0644) < 0 && errno == EEXIST;
    ok = ok && unlink("/TMP/SYSTEST.NE") < 0 && errno == EISDIR;
    ok = ok && chdir("/TMP/SYSTEST.NE/F") < 0 && errno == ENOTDIR;
    unlink("/TMP/SYSTEST.NE/F");
    rmdir("/TMP/SYSTEST.NE");
    check(ok, "system calls set specific errno values");
}

static int file_text(const char* path, char* out, int cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int n = (int)read(fd, out, (size_t)cap - 1);
    close(fd);
    if (n >= 0) out[n] = '\0';
    return n;
}

static void put_file(const char* path, const char* text) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    write(fd, text, strlen(text));
    close(fd);
}

/* rename moves directory entries; open descriptors follow the file. */
static void test_rename(void) {
    char buf[64];
    put_file("/TMP/SYSTEST.RA", "alpha");
    put_file("/TMP/SYSTEST.RB", "beta");
    int ok = rename("/TMP/SYSTEST.RA", "/TMP/SYSTEST.RB") == 0 &&
             file_text("/TMP/SYSTEST.RB", buf, sizeof(buf)) == 5 && !strcmp(buf, "alpha") &&
             access("/TMP/SYSTEST.RA", F_OK) != 0;
    check(ok, "rename replaces the target file");

    mkdir("/TMP/SYSTEST.D1", 0755);
    mkdir("/TMP/SYSTEST.D1/SUB", 0755);
    put_file("/TMP/SYSTEST.D1/SUB/F", "deep");
    int fd = open("/TMP/SYSTEST.D1/SUB/F", O_WRONLY | O_APPEND);
    ok = rename("/TMP/SYSTEST.D1", "/TMP/SYSTEST.D2") == 0 && fd >= 0 && write(fd, "er", 2) == 2;
    close(fd);
    ok = ok && file_text("/TMP/SYSTEST.D2/SUB/F", buf, sizeof(buf)) == 6 && !strcmp(buf, "deeper");
    ok = ok && rename("/TMP/SYSTEST.D2", "/TMP/SYSTEST.D2/SUB/X") < 0;
    check(ok, "rename moves a directory tree; open files follow it");
    unlink("/TMP/SYSTEST.D2/SUB/F");
    rmdir("/TMP/SYSTEST.D2/SUB");
    rmdir("/TMP/SYSTEST.D2");
    unlink("/TMP/SYSTEST.RB");
}

static void test_truncate(void) {
    char buf[32];
    put_file("/TMP/SYSTEST.TR", "0123456789");
    int fd = open("/TMP/SYSTEST.TR", O_RDWR);
    struct stat st;
    int ok = fd >= 0 && ftruncate(fd, 4) == 0 && fstat(fd, &st) == 0 && st.st_size == 4;
    ok = ok && ftruncate(fd, 8) == 0 && lseek(fd, 0, SEEK_SET) == 0 && read(fd, buf, sizeof(buf)) == 8 &&
         !memcmp(buf, "0123\0\0\0\0", 8);
    close(fd);
    ok = ok && truncate("/TMP/SYSTEST.TR", 0) == 0 && stat("/TMP/SYSTEST.TR", &st) == 0 && st.st_size == 0;
    check(ok, "ftruncate shrinks and grows with zeroes");
    unlink("/TMP/SYSTEST.TR");
}

static void test_stdio(void) {
    char line[64];
    FILE* f = fopen("/TMP/SYSTEST.SIO", "w+");
    int ok = f && fputs("first line\nsecond\n", f) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
             fgets(line, sizeof(line), f) && !strcmp(line, "first line\n") &&
             ftell(f) == 11 && fseek(f, 0, SEEK_CUR) == 0 && fputs("SECOND", f) >= 0 &&
             fseek(f, 0, SEEK_SET) == 0 && fread(line, 1, 18, f) == 18 && !memcmp(line + 11, "SECOND\n", 7);
    if (f) fclose(f);
    check(ok, "stdio read/write streams switch direction");

    FILE* t = tmpfile();
    ok = t && fprintf(t, "%d", 12345) == 5 && fseek(t, 0, SEEK_SET) == 0 && fscanf(t, "%d", &ok) == 1 && ok == 12345;
    if (t) fclose(t);
    check(ok, "tmpfile is readable and writable");

    /* A child that exits without fclose still gets its data written. */
    pid_t pid = fork();
    if (pid == 0) {
        FILE* g = fopen("/TMP/SYSTEST.EXI", "w");
        fputs("flushed at exit", g);
        exit(0);
    }
    waitpid(pid, NULL, 0);
    ok = file_text("/TMP/SYSTEST.EXI", line, sizeof(line)) == 15;
    check(ok, "exit flushes open streams");

    int null_fd = open("/dev/null", O_RDWR), zero_fd = open("/dev/zero", O_RDONLY);
    memset(line, 7, sizeof(line));
    ok = null_fd >= 0 && zero_fd >= 0 && write(null_fd, "gone", 4) == 4 && read(null_fd, line, 8) == 0 &&
         read(zero_fd, line, 8) == 8 && !memcmp(line, "\0\0\0\0\0\0\0\0", 8);
    close(null_fd);
    close(zero_fd);
    check(ok, "/dev/null and /dev/zero");
    unlink("/TMP/SYSTEST.EXI");
    unlink("/TMP/SYSTEST.SIO");
}

static void test_math(void) {
    volatile double big = 1e22, zero = 0.0, inf = 1.0 / zero;
    int ok = fabs(sin(big) - (-0.8522008497671888)) < 1e-15 && fabs(cos(M_PI) + 1.0) < 1e-16 &&
             isnan(sin(inf)) && pow(-8.0, 1.0 / 3.0) != pow(-8.0, 1.0 / 3.0) && cbrt(-8.0) == -2.0 &&
             fabs(exp(1.0) - M_E) < 4.5e-16 && log10(1000.0) == 3.0 && log2(1024.0) == 10.0 &&
             atan2(-0.0, -1.0) == -M_PI && hypot(3e300, 4e300) == 5e300 && fmod(10.5, 3.0) == 1.5 &&
             signbit(fabs(-0.0)) == 0 && round(-2.5) == -3.0 && trunc(-2.7) == -2.0 && sqrt(2.0) * sqrt(2.0) != 0;
    check(ok, "libm accuracy and special values");
}

static void test_shell(void) {
    int status = system("echo hello > /TMP/SYSTEST.SH && exit 3");
    char buf[32];
    int ok = WIFEXITED(status) && WEXITSTATUS(status) == 3 &&
             file_text("/TMP/SYSTEST.SH", buf, sizeof(buf)) == 6 && !strcmp(buf, "hello\n");
    check(ok, "system() runs sh -c with redirection and exit status");
    FILE* p = popen("echo one; echo two", "r");
    ok = p && fgets(buf, sizeof(buf), p) && !strcmp(buf, "one\n") &&
         fgets(buf, sizeof(buf), p) && !strcmp(buf, "two\n") && !fgets(buf, sizeof(buf), p);
    if (p) ok = pclose(p) == 0 && ok;
    check(ok, "popen reads a command's output");
    unlink("/TMP/SYSTEST.SH");
}

int main(void) {
    /* Line by line even into a file: the tests fork, and a child would
     * otherwise write the output still buffered again when it exits. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("systest: kernel and libc regression checks\n");
    test_fstat();
    test_file_writes();
    test_directory_growth();
    test_mmap_reuse();
    test_orphans();
    test_child_fault();
    test_cwd();
    test_many_processes();
    test_fpu_isolation();
    test_malloc();
    test_libc_formatting();
    test_errno();
    test_rename();
    test_truncate();
    test_stdio();
    test_math();
    test_shell();
    printf("systest: %d failed\n", g_failed);
    return g_failed ? 1 : 0;
}
