/* systest: kernel and libc regression checks. Installed to /USR/BIN/TESTS.
 * Prints one PASS/FAIL line per check and "systest: N failed" at the end. */
#include <fcntl.h>
#include <sys/file.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cykos/syscall.h>
#include <errno.h>
#include <signal.h>
#include <math.h>
#include <ctype.h>
#include <locale.h>
#include <langinfo.h>
#include <wchar.h>
#include <wctype.h>
#include <uchar.h>
#include <stdint.h>
#include <inttypes.h>
#include <libgen.h>
#include <dirent.h>
#include <fenv.h>
#include <pthread.h>
#include <sys/ucontext.h>
#include <sys/eventfd.h>
#include <sys/epoll.h>
#include <poll.h>
#include <time.h>

static int g_failed;
static volatile sig_atomic_t g_signal_seen;
static volatile sig_atomic_t g_siginfo_flags;
static volatile sig_atomic_t g_thread_signal_seen;
static pthread_t g_signal_target;

static void check(int ok, const char* what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_failed++;
}

static void test_signal_handler(int signal) {
    g_signal_seen = signal;
}

static void test_siginfo_handler(int signal, siginfo_t* info, void* context) {
    ucontext_t* user_context = (ucontext_t*)context;
    g_siginfo_flags = (signal == SIGUSR1 ? 1 : 0) |
        (info && info->si_signo == signal ? 2 : 0) |
        (user_context ? 4 : 0) |
        (user_context && user_context->uc_mcontext.gregs[REG_EIP] != 0 ? 8 : 0) |
        (user_context && user_context->uc_mcontext.fpregs != NULL ? 16 : 0);
}

static void test_thread_signal_handler(int signal) {
    g_thread_signal_seen = signal;
}

static void test_signals(void) {
    struct sigaction action, old_action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = test_signal_handler;
    sigemptyset(&action.sa_mask);
    int ok = sigaction(SIGUSR1, &action, &old_action) == 0;
    g_signal_seen = 0;
    ok = ok && raise(SIGUSR1) == 0 && g_signal_seen == SIGUSR1;
    check(ok, "raise delivers a registered signal handler");

    memset(&action, 0, sizeof(action));
    action.sa_sigaction = test_siginfo_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    g_siginfo_flags = 0;
    ok = sigaction(SIGUSR1, &action, NULL) == 0 && raise(SIGUSR1) == 0 &&
         g_siginfo_flags == 31;
    check(ok, "SA_SIGINFO receives signal info and i386 context");

    memset(&action, 0, sizeof(action));
    action.sa_handler = test_signal_handler;
    sigemptyset(&action.sa_mask);
    sigaction(SIGUSR1, &action, NULL);
    sigset_t blocked, previous, pending;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGUSR1);
    ok = sigprocmask(SIG_BLOCK, &blocked, &previous) == 0;
    g_signal_seen = 0;
    ok = ok && raise(SIGUSR1) == 0 && sigpending(&pending) == 0 &&
         sigismember(&pending, SIGUSR1) == 1 && g_signal_seen == 0;
    sigprocmask(SIG_UNBLOCK, &blocked, NULL);
    ok = ok && g_signal_seen == SIGUSR1;
    sigprocmask(SIG_BLOCK, &blocked, NULL);
    g_signal_seen = 0;
    sigset_t suspend_mask = blocked;
    sigdelset(&suspend_mask, SIGUSR1);
    g_signal_target = pthread_self();
    if (pthread_kill(g_signal_target, SIGUSR1) != 0) {
        sigprocmask(SIG_SETMASK, &previous, NULL);
        check(0, "sigsuspend delivers a pending thread signal and restores its mask");
        return;
    }
    errno = 0;
    int suspend_result = sigsuspend(&suspend_mask);
    int suspend_errno = errno;
    sigset_t restored_mask;
    sigprocmask(SIG_BLOCK, NULL, &restored_mask);
    int restored_signal = sigismember(&restored_mask, SIGUSR1);
    ok = ok && suspend_result == -1 && suspend_errno == EINTR &&
         g_signal_seen == SIGUSR1 &&
         restored_signal == 1;
    sigprocmask(SIG_SETMASK, &previous, NULL);
    check(ok, "sigsuspend delivers a pending thread signal and restores its mask");

    memset(&action, 0, sizeof(action));
    action.sa_handler = test_thread_signal_handler;
    sigemptyset(&action.sa_mask);
    sigaction(SIGUSR2, &action, NULL);
    g_thread_signal_seen = 0;
    int sent = pthread_kill(pthread_self(), SIGUSR2) == 0;
    check(sent && g_thread_signal_seen == SIGUSR2,
          "pthread_kill delivers to the calling thread");

    /* Programs set only the POSIX fields; the rest of the structure may
     * hold whatever was on the stack (sa_restorer included). */
    memset(&action, 0xA5, sizeof(action));
    action.sa_handler = test_signal_handler;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    g_signal_seen = 0;
    ok = sigaction(SIGUSR1, &action, NULL) == 0 && raise(SIGUSR1) == 0 &&
         g_signal_seen == SIGUSR1;
    check(ok, "sigaction ignores an uninitialized sa_restorer");
    sigaction(SIGUSR1, &old_action, NULL);
}

static int set_lock(int fd, int cmd, short type, off_t start, off_t length) {
    struct flock lock;
    memset(&lock, 0, sizeof(lock));
    lock.l_type = type;
    lock.l_whence = SEEK_SET;
    lock.l_start = start;
    lock.l_len = length;
    return fcntl(fd, cmd, &lock);
}

/* POSIX record locks between two processes. The parent write-locks bytes
 * 0-49 and read-locks 80-89; the child checks that it cannot take those
 * bytes, sees the parent as their owner, can share the read lock, and that
 * F_SETLKW waits until the parent's close() releases its locks. */
static void test_record_locks(void) {
    int fd = open("/TMP/SYSTEST.LCK", O_RDWR | O_CREAT | O_TRUNC, 0644);
    char data[100];
    memset(data, 'L', sizeof(data));
    int ready[2];
    int ok = fd >= 0 && write(fd, data, sizeof(data)) == (int)sizeof(data) && pipe(ready) == 0 &&
             set_lock(fd, F_SETLK, F_WRLCK, 0, 50) == 0 &&
             set_lock(fd, F_SETLK, F_RDLCK, 80, 10) == 0;
    if (!ok) {
        check(0, "record locks: fcntl F_SETLK takes locks");
        if (fd >= 0) close(fd);
        return;
    }
    pid_t parent = getpid();
    pid_t child = fork();
    if (child == 0) {
        int failed = 0;
        int cfd = open("/TMP/SYSTEST.LCK", O_RDWR);
        errno = 0;
        if (cfd < 0 || set_lock(cfd, F_SETLK, F_WRLCK, 10, 10) != -1 || errno != EAGAIN) failed |= 1;
        struct flock query;
        memset(&query, 0, sizeof(query));
        query.l_type = F_WRLCK;
        query.l_whence = SEEK_SET;
        query.l_start = 10;
        query.l_len = 10;
        if (fcntl(cfd, F_GETLK, &query) != 0 || query.l_type != F_WRLCK || query.l_pid != parent ||
            query.l_start != 0 || query.l_len != 50) failed |= 2;
        if (set_lock(cfd, F_SETLK, F_WRLCK, 60, 10) != 0) failed |= 4;    /* free bytes */
        if (set_lock(cfd, F_SETLK, F_RDLCK, 85, 1) != 0) failed |= 8;     /* shared read */
        errno = 0;
        if (set_lock(cfd, F_SETLK, F_WRLCK, 85, 1) != -1 || errno != EAGAIN) failed |= 16;
        (void)write(ready[1], "r", 1);
        if (set_lock(cfd, F_SETLKW, F_WRLCK, 0, 10) != 0) failed |= 32;  /* waits for close */
        close(cfd);
        _exit(failed);
    }
    char c = 0;
    ok = child > 0 && read(ready[0], &c, 1) == 1;
    struct flock query;
    memset(&query, 0, sizeof(query));
    query.l_type = F_RDLCK;
    query.l_whence = SEEK_SET;
    query.l_start = 60;
    query.l_len = 1;
    ok = ok && fcntl(fd, F_GETLK, &query) == 0 && query.l_type == F_WRLCK && query.l_pid == child;
    struct timespec pause = { 0, 200 * 1000 * 1000 };
    nanosleep(&pause, NULL);
    close(fd);                                 /* releases the parent's locks */
    int status = -1;
    ok = ok && waitpid(child, &status, 0) == child && WIFEXITED(status);
    if (ok && WEXITSTATUS(status) != 0) {
        printf("  record locks: child checks failed (mask %d)\n", WEXITSTATUS(status));
        ok = 0;
    }
    close(ready[0]);
    close(ready[1]);
    unlink("/TMP/SYSTEST.LCK");
    check(ok, "record locks: F_SETLK, F_GETLK, shared read locks, F_SETLKW, release on close");
}

/* dup and fork copy a descriptor's open file description, so the copies
 * share one file offset (POSIX): output from both ends up in sequence. */
static void test_shared_offsets(void) {
    int fd = open("/TMP/SYSTEST.OFS", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int copy = fd >= 0 ? dup(fd) : -1;
    int ok = copy >= 0 && write(fd, "ab", 2) == 2 && write(copy, "cd", 2) == 2 &&
             lseek(fd, 0, SEEK_CUR) == 4 && lseek(copy, 0, SEEK_CUR) == 4;
    pid_t child = ok ? fork() : -1;
    if (child == 0) _exit(write(fd, "ef", 2) == 2 ? 0 : 1);
    int status = -1;
    ok = ok && child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0 && lseek(copy, 0, SEEK_CUR) == 6 && write(fd, "gh", 2) == 2;
    char text[16] = { 0 };
    int other = open("/TMP/SYSTEST.OFS", O_RDONLY);
    ok = ok && other >= 0 && read(other, text, sizeof(text) - 1) == 8 && strcmp(text, "abcdefgh") == 0 &&
         lseek(other, 0, SEEK_CUR) == 8 && lseek(copy, 0, SEEK_CUR) == 8;
    /* A separate open() has its own offset. */
    ok = ok && lseek(other, 2, SEEK_SET) == 2 && lseek(fd, 0, SEEK_CUR) == 8;
    if (other >= 0) close(other);
    if (copy >= 0) close(copy);
    if (fd >= 0) close(fd);
    unlink("/TMP/SYSTEST.OFS");
    check(ok, "dup and fork share a file offset; open() gets its own");
}

/* F_SETFL on one descriptor changes the status flags of its copies (one
 * open file description), not those of a separate open(). */
static void test_shared_status_flags(void) {
    int p[2] = { -1, -1 };
    int ok = pipe(p) == 0;
    int copy = ok ? dup(p[0]) : -1;
    ok = ok && copy >= 0 && fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK) == 0 &&
         (fcntl(copy, F_GETFL) & O_NONBLOCK) != 0;
    char c;
    ok = ok && read(copy, &c, 1) == -1 && errno == EAGAIN;
    pid_t child = ok ? fork() : -1;
    if (child == 0) _exit(fcntl(p[0], F_SETFL, 0) == 0 ? 0 : 1);
    int status = -1;
    ok = ok && child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0 && (fcntl(copy, F_GETFL) & O_NONBLOCK) == 0;
    int fd = open("/TMP/SYSTEST.FL", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int fcopy = fd >= 0 ? dup(fd) : -1;
    int other = fd >= 0 ? open("/TMP/SYSTEST.FL", O_RDWR) : -1;
    ok = ok && fcopy >= 0 && other >= 0 && fcntl(fd, F_SETFL, O_APPEND) == 0 &&
         (fcntl(fcopy, F_GETFL) & O_APPEND) != 0 && (fcntl(other, F_GETFL) & O_APPEND) == 0 &&
         (fcntl(fcopy, F_GETFL) & O_ACCMODE) == O_RDWR;
    if (other >= 0) close(other);
    if (fcopy >= 0) close(fcopy);
    if (fd >= 0) close(fd);
    unlink("/TMP/SYSTEST.FL");
    if (copy >= 0) close(copy);
    if (p[0] >= 0) { close(p[0]); close(p[1]); }
    check(ok, "F_SETFL reaches dup and fork copies, not another open()");
}

/* flock(): whole-file locks owned by the open file description. */
static void test_flock(void) {
    int fd = open("/TMP/SYSTEST.FLK", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int other = fd >= 0 ? open("/TMP/SYSTEST.FLK", O_RDWR) : -1;
    int copy = fd >= 0 ? dup(fd) : -1;
    int ok = other >= 0 && copy >= 0 && flock(fd, LOCK_EX) == 0;
    errno = 0;
    ok = ok && flock(other, LOCK_SH | LOCK_NB) == -1 && errno == EWOULDBLOCK;   /* separate open() */
    ok = ok && flock(copy, LOCK_SH | LOCK_NB) == 0;          /* same description: converts it */
    ok = ok && flock(other, LOCK_SH | LOCK_NB) == 0;         /* two shared locks */
    ok = ok && set_lock(other, F_SETLK, F_WRLCK, 0, 0) == 0; /* fcntl locks are separate */
    errno = 0;
    ok = ok && flock(fd, LOCK_EX | LOCK_NB) == -1 && errno == EWOULDBLOCK;
    ok = ok && flock(other, LOCK_UN) == 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
    /* A forked child shares the description, so its lock is the parent's. */
    pid_t child = ok ? fork() : -1;
    if (child == 0) {
        int failed = 0;
        int mine = open("/TMP/SYSTEST.FLK", O_RDONLY);
        if (flock(copy, LOCK_EX | LOCK_NB) != 0) failed |= 1;
        errno = 0;
        if (mine < 0 || flock(mine, LOCK_SH | LOCK_NB) != -1 || errno != EWOULDBLOCK) failed |= 2;
        close(copy);
        close(fd);
        if (flock(mine, LOCK_SH) != 0) failed |= 4;          /* waits for the parent's last copy */
        _exit(failed);
    }
    struct timespec pause = { 0, 200 * 1000 * 1000 };
    if (ok) nanosleep(&pause, NULL);
    close(copy);                     /* the lock stays: `fd` shares the description */
    close(fd);                       /* the last copy: releases it */
    int status = -1;
    ok = ok && waitpid(child, &status, 0) == child && WIFEXITED(status);
    if (ok && WEXITSTATUS(status) != 0) {
        printf("  flock: child checks failed (mask %d)\n", WEXITSTATUS(status));
        ok = 0;
    }
    if (other >= 0) close(other);
    unlink("/TMP/SYSTEST.FLK");
    check(ok, "flock: shared and exclusive locks, per open file description, released on last close");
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

/* The console stdio has no descriptor slot of its own; copies of it (dup,
 * dup2, F_DUPFD) must still reach the console, also after stdout itself has
 * been redirected, as programs that save and restore stdout do. */
static void test_console_dup(void) {
    int saved = dup(1);
    int cloexec = fcntl(1, F_DUPFD_CLOEXEC, 10);
    struct stat st;
    int ok = saved >= 3 && cloexec >= 10 && (fcntl(cloexec, F_GETFD) & FD_CLOEXEC) &&
             write(saved, "", 0) == 0 && fstat(saved, &st) == 0 && S_ISCHR(st.st_mode) &&
             lseek(saved, 0, SEEK_CUR) == -1 && errno == ESPIPE;
    int fd = open("/TMP/SYSTEST.DUP", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (ok && fd >= 0 && dup2(fd, 1) == 1) {
        int a = write(1, "file", 4) == 4;              /* goes to the file */
        int b = write(saved, "\r", 1) == 1;            /* still the console */
        ok = a && b && dup2(saved, 1) == 1;             /* stdout back on the console */
    } else ok = 0;
    if (fd >= 0) close(fd);
    struct stat f;
    ok = ok && stat("/TMP/SYSTEST.DUP", &f) == 0 && f.st_size == 4;
    ok = ok && dup2(2, 2) == 2 && isatty(saved) == isatty(2);
    if (saved >= 0) close(saved);
    if (cloexec >= 0) close(cloexec);
    unlink("/TMP/SYSTEST.DUP");
    check(ok, "dup, dup2 and F_DUPFD_CLOEXEC of console stdout");
    check(fabs(j0(1.0) - 0.76519768655796661) < 1e-14 && fabs(y1(2.0) - -0.10703243154093754) < 1e-14 &&
          fabs(jn(3, 2.5) - 0.21660039103911352) < 1e-14 && fabs(yn(2, 30.0) - 0.12292410306411385) < 1e-14,
          "Bessel functions j0, y1, jn, yn");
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
    for (int i = 0; ok && i < 300; i++) {
        snprintf(path, sizeof(path), "/TMP/SYSTDIR/FILE_NUMBER_%03d.TXT", i);
        int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        ok = fd >= 0 && write(fd, path, 8) == 8;
        if (fd >= 0) close(fd);
        if (ok) created++;
    }
    check(ok, "create 300 files in one directory");
    struct stat st;
    snprintf(path, sizeof(path), "/TMP/SYSTDIR/FILE_NUMBER_%03d.TXT", 299);
    check(stat(path, &st) == 0 && st.st_size == 8, "last created file is reachable");
    int listed = 0, seen_last = 0;
    DIR* d = opendir("/TMP/SYSTDIR");
    for (struct dirent* e; d && (e = readdir(d)) != NULL;) {
        if (strncmp(e->d_name, "FILE_NUMBER_", 12) == 0) listed++;
        if (strcmp(e->d_name, "FILE_NUMBER_299.TXT") == 0) seen_last = 1;
    }
    if (d) closedir(d);
    check(listed == 300 && seen_last, "readdir returns all 300 entries");
    int slash = mkdir("/TMP/SYSTDIR/SUB/", 0755) == 0 && stat("/TMP/SYSTDIR/SUB", &st) == 0 &&
                S_ISDIR(st.st_mode) && mkdir("/TMP/SYSTDIR/SUB//", 0755) < 0 && errno == EEXIST &&
                rmdir("/TMP/SYSTDIR/SUB/") == 0 && stat("/TMP/SYSTDIR/SUB", &st) < 0;
    check(slash, "mkdir and rmdir accept trailing slashes");
    /* The lock-file pattern (git, editors): exclusive create, close-on-exec. */
    int lock = open("/TMP/SYSTDIR/X.LOCK", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    int again = open("/TMP/SYSTDIR/X.LOCK", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    check(lock >= 0 && again < 0 && errno == EEXIST, "open O_CREAT|O_EXCL|O_CLOEXEC locks a file");
    if (lock >= 0) close(lock);
    unlink("/TMP/SYSTDIR/X.LOCK");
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
/* strftime: every conversion, the GNU flags, and 0 for a buffer too small. */
static void test_strftime(void) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = 126, tm.tm_mon = 11, tm.tm_mday = 10, tm.tm_hour = 8, tm.tm_min = 38, tm.tm_sec = 5;
    tm.tm_wday = 4, tm.tm_yday = 343;
    static const char* const cases[][2] = {
        { "%A, %d %B %Y", "Thursday, 10 December 2026" },
        { "%c", "Thu Dec 10 08:38:05 2026" },
        { "%D|%F|%r|%R|%T|%x|%X", "12/10/26|2026-12-10|08:38:05 AM|08:38|08:38:05|12/10/26|08:38:05" },
        { "%j %U %W %V %G %g %u %w", "344 49 49 50 2026 26 4 4" },
        { "%-d %_m %^a %10A| %I %l %p %P %C %y %z", "10 12 THU   Thursday| 08  8 AM am 20 26 +0000" },
        { "%Ex %Oy %e %k %%", "12/10/26 26 10  8 %" },
        { "%s", "1796891885" },
    };
    char buf[128];
    int bad = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t n = strftime(buf, sizeof(buf), cases[i][0], &tm);
        if (n != strlen(cases[i][1]) || strcmp(buf, cases[i][1])) {
            printf("  strftime \"%s\" gave \"%s\"\n", cases[i][0], buf);
            bad = 1;
        }
    }
    check(!bad, "strftime conversions");
    check(strftime(buf, 5, "%A", &tm) == 0, "strftime returns 0 when the result does not fit");
    struct tm j;
    memset(&j, 0, sizeof(j));
    j.tm_year = 121, j.tm_mday = 1, j.tm_wday = 5; /* 2021-01-01 is in 2020's week 53 */
    strftime(buf, sizeof(buf), "%G-W%V-%u", &j);
    check(!strcmp(buf, "2020-W53-5"), "strftime ISO week at the start of a year");
    j.tm_year = 124, j.tm_mon = 11, j.tm_mday = 30, j.tm_yday = 364, j.tm_wday = 1; /* 2024-12-30 */
    strftime(buf, sizeof(buf), "%G-W%V-%u", &j);
    check(!strcmp(buf, "2025-W01-1"), "strftime ISO week at the end of a year");
}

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

/* C99 math added for libstdc++: gamma, error function, long double. */
static void test_math_c99(void) {
    int q;
    long double ip;
    int ok = erf(0.5) > 0.5204998778130464 && erf(0.5) < 0.5204998778130466 &&
             fabs(erfc(3.0) - 2.209049699858544e-05) < 1e-19 && tgamma(5.0) == 24.0 &&
             fabs(tgamma(0.5) * tgamma(0.5) - M_PI) < 1e-14 && lgamma(1.0) == 0.0 &&
             fabs(lgamma(100.0) - 359.13420536957540) < 1e-11 &&
             roundl(-2.5L) == -3.0L && truncl(2.7L) == 2.0L && remquol(10.5L, 3.0L, &q) == -1.5L && q == 4 &&
             nextafterl(1.0L, 2.0L) - 1.0L == 0x1p-63L && modfl(-3.75L, &ip) == -0.75L && ip == -3.0L &&
             scalbnl(3.0L, 10) == 3072.0L && ilogbl(1000.0L) == 9 && fmaxl(-0.0L, 0.0L) == 0.0L &&
             !signbit(fmaxl(-0.0L, 0.0L)) && llroundf(2.5f) == 3 && sizeof(double_t) == sizeof(long double);
    check(ok, "C99 math: erf, gamma, long double rounding");
}

/* The x87 and SSE floating-point environment. */
static void test_fenv(void) {
    volatile double one = 1.0, three = 3.0, zero = 0.0, r;
    feclearexcept(FE_ALL_EXCEPT);
    r = one / three;
    int inexact = fetestexcept(FE_INEXACT) != 0 && !fetestexcept(FE_DIVBYZERO);
    feclearexcept(FE_ALL_EXCEPT);
    r = one / zero;
    int divzero = fetestexcept(FE_DIVBYZERO) != 0;
    fesetround(FE_UPWARD);
    volatile float up = (float)one / (float)three;
    int round_ok = fegetround() == FE_UPWARD;
    fesetround(FE_DOWNWARD);
    volatile float down = (float)one / (float)three;
    fesetround(FE_TONEAREST);
    fenv_t env;
    feholdexcept(&env);
    r = one / zero;
    feupdateenv(&env);
    (void)r;
    check(inexact && divzero && round_ok && up > down && fetestexcept(FE_DIVBYZERO) &&
          fegetround() == FE_TONEAREST, "fenv: exception flags and rounding modes");
}

/* A path longer than 128 bytes that resolves to a short one, as GCC's
 * relative search paths do. */
static void test_long_path(void) {
    char path[300] = "/usr";
    while (strlen(path) < 200) strcat(path, "/lib/..");
    strcat(path, "/lib/libc.a");
    struct stat st;
    int fd = open(path, O_RDONLY);
    check(strlen(path) > 128 && stat(path, &st) == 0 && st.st_size > 0 && fd >= 0,
          "paths over 128 bytes that resolve to a short one");
    if (fd >= 0) close(fd);
}

/* /dev/urandom and /dev/random read random bytes. */
static void test_dev_random(void) {
    unsigned char a[32], b[32];
    int fd = open("/dev/urandom", O_RDONLY);
    int fd2 = open("/dev/random", O_RDONLY);
    int ok = fd >= 0 && fd2 >= 0 && read(fd, a, sizeof(a)) == (int)sizeof(a) &&
             read(fd2, b, sizeof(b)) == (int)sizeof(b) && memcmp(a, b, sizeof(a)) != 0;
    int nonzero = 0;
    for (unsigned i = 0; i < sizeof(a); i++) nonzero |= a[i];
    if (fd >= 0) close(fd);
    if (fd2 >= 0) close(fd2);
    check(ok && nonzero, "/dev/urandom and /dev/random");
}

/* mprotect, madvise and mincore on anonymous memory (no fault taken). */
static void test_mprotect(void) {
    unsigned char* p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unsigned char vec[3] = {0, 0, 0};
    int ok = p != MAP_FAILED;
    if (ok) {
        memset(p, 0x5a, 3 * 4096);
        ok = mprotect(p + 4096, 4096, PROT_READ) == 0 && p[4096] == 0x5a &&
             mprotect(p + 4096, 4096, PROT_READ | PROT_WRITE) == 0 &&
             madvise(p, 4096, MADV_DONTNEED) == 0 && p[0] == 0 && p[4096] == 0x5a &&
             mincore(p, 3 * 4096, vec) == 0 && vec[0] && vec[2] &&
             mprotect(p, 4096, PROT_NONE) == 0 &&
             /* the kernel refuses to touch inaccessible memory */
             read(open("/dev/zero", O_RDONLY), p, 16) < 0 &&
             mprotect(p, 4096, PROT_READ | PROT_WRITE) == 0;
        /* nor writes into read-only memory: EFAULT, as on Linux */
        int pipe_fds[2];
        ok = ok && mprotect(p, 4096, PROT_READ) == 0 &&
             read(open("/dev/zero", O_RDONLY), p, 16) < 0 && errno == EFAULT &&
             pipe((int*)p) < 0 && errno == EFAULT && pipe(pipe_fds) == 0;
        if (ok) { close(pipe_fds[0]); close(pipe_fds[1]); }
        munmap(p, 3 * 4096);
    }
    check(ok && mprotect((void*)0x10, 4096, PROT_READ) != 0, "mprotect, madvise(MADV_DONTNEED), mincore");

    /* Code runs from PROT_EXEC pages only (when the CPU has NX). */
    unsigned char* code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pid_t child = -1;
    int status = -1, ran = 0;
    if (code != MAP_FAILED) {
        code[0] = 0xB8; code[1] = 42; code[2] = code[3] = code[4] = 0;   /* mov $42, %eax */
        code[5] = 0xC3;                                                  /* ret */
        ran = mprotect(code, 4096, PROT_READ | PROT_EXEC) == 0 && ((int (*)(void))code)() == 42;
        child = fork();
        if (child == 0) {
            mprotect(code, 4096, PROT_READ);
            _exit(((int (*)(void))code)() == 42 ? 3 : 0);   /* the call should fault */
        }
        munmap(code, 4096);
    }
    int no_nx = 1;
    unsigned int a = 0x80000000u, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (a >= 0x80000001u) {
        a = 0x80000001u;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        no_nx = !(d & (1u << 20));
    }
    check(ran && child > 0 && waitpid(child, &status, 0) == child &&
          (no_nx || !WIFEXITED(status) || WEXITSTATUS(status) != 3), "PROT_EXEC runs, NX pages fault");
}

/* UTF-8 multibyte conversion and the locale that selects it. */
/* A read-only file mapping comes from the kernel's file cache: its pages
 * are sealed (no write access, even through mprotect), and a change to the
 * file drops the cached copy, so a new mapping sees the new contents. */
static int write_pattern(const char* path, unsigned char* data, unsigned int size, unsigned char seed) {
    for (unsigned int i = 0; i < size; i++) data[i] = (unsigned char)(i * 7u + seed);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return 0;
    int ok = write(fd, data, size) == (ssize_t)size;
    return close(fd) == 0 && ok;
}

static void test_mmap_file(void) {
    static unsigned char data[3 * 4096 + 100];
    const char* path = "/TMP/SYSTEST.MAP";
    int ok = write_pattern(path, data, sizeof(data), 1);
    int fd = ok ? open(path, O_RDONLY) : -1;
    unsigned char* p = fd >= 0 ? mmap(NULL, sizeof(data), PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    ok = p != MAP_FAILED && !memcmp(p, data, sizeof(data));
    check(ok, "read-only file mmap shows the file");
    errno = 0;
    int sealed = p != MAP_FAILED && mprotect(p, 4096, PROT_READ | PROT_WRITE) == -1 && errno == EACCES;
    check(sealed, "read-only file mmap comes from the sealed file cache");
    if (p != MAP_FAILED) munmap(p, sizeof(data));
    if (fd >= 0) close(fd);

    /* Rewriting the file, then writing into it in place, drops the cache. */
    ok = write_pattern(path, data, sizeof(data), 2);
    fd = ok ? open(path, O_RDWR) : -1;
    p = fd >= 0 ? mmap(NULL, sizeof(data), PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    ok = p != MAP_FAILED && !memcmp(p, data, sizeof(data));
    if (p != MAP_FAILED) munmap(p, sizeof(data));
    ok = ok && lseek(fd, 4096, SEEK_SET) == 4096 && write(fd, "CYKOS", 5) == 5;
    memcpy(data + 4096, "CYKOS", 5);
    p = fd >= 0 ? mmap(NULL, sizeof(data), PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    ok = ok && p != MAP_FAILED && !memcmp(p, data, sizeof(data));
    if (p != MAP_FAILED) munmap(p, sizeof(data));
    if (fd >= 0) close(fd);
    check(ok, "file mmap sees a rewritten and an updated file");
    unlink(path);
}

static void test_wide_chars(void) {
    const char* utf8 = "caf\xc3\xa9 \xe4\xb8\x96\xf0\x9f\x98\x80";
    wchar_t wbuf[16];
    char back[32];
    int c_locale = MB_CUR_MAX == 1 && mbstowcs(wbuf, utf8, 16) == strlen(utf8);
    int switched = setlocale(LC_ALL, "C.UTF-8") != NULL && MB_CUR_MAX == 4;
    size_t n = mbstowcs(wbuf, utf8, 16);
    int decoded = n == 7 && wbuf[3] == 0xE9 && wbuf[5] == 0x4E16 && wbuf[6] == 0x1F600;
    int encoded = wcstombs(back, wbuf, sizeof(back)) == strlen(utf8) && strcmp(back, utf8) == 0;
    mbstate_t st = {0, 0};
    wchar_t wc;
    int partial = mbrtowc(&wc, "\xe4\xb8", 2, &st) == (size_t)-2 && mbrtowc(&wc, "\x96", 1, &st) == 1 &&
                  wc == 0x4E16 && mbrtowc(&wc, "\xc0\x80", 2, &st) == (size_t)-1;   /* overlong */
    char16_t c16;
    mbstate_t s16 = {0, 0};
    int utf16 = mbrtoc16(&c16, "\xf0\x9f\x98\x80", 4, &s16) == 4 && c16 == 0xD83D &&
                mbrtoc16(&c16, "", 0, &s16) == (size_t)-3 && c16 == 0xDE00;
    snprintf(back, sizeof(back), "[%ls|%lc]", L"\u00e9t\u00e9", (wint_t)0x4E16);
    int printed = strcmp(back, "[\xc3\xa9t\xc3\xa9|\xe4\xb8\x96]") == 0;
    wchar_t ws[32];
    int wide_fmt = swprintf(ws, 32, L"%d-%ls", 42, L"\u4e16") == 4 && wcscmp(ws, L"42-\u4e16") == 0;
    int classes = iswalpha(0xE9) && iswupper(0x416) && towlower(0x416) == 0x436 && towupper(0x3C2) == 0x3A3 &&
                  !iswalpha(0x2014) && iswpunct(0x2014) && wcwidth(0x4E16) == 2 && wcwidth(0x301) == 0;
    setlocale(LC_ALL, "C");
    check(c_locale && switched && decoded && encoded && partial && utf16 && printed && wide_fmt && classes &&
          MB_CUR_MAX == 1, "UTF-8 locale: mbrtowc, wcrtomb, %ls, swprintf, wctype");
}

/* POSIX locale objects: uselocale() changes the calling thread's locale
 * without touching the global one. */
static void test_locale_objects(void) {
    locale_t utf8 = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0);
    int created = utf8 != (locale_t)0;
    int bad_name = newlocale(LC_ALL_MASK, "xx_XX.LATIN1", (locale_t)0) == (locale_t)0 && errno == ENOENT;
    locale_t previous = uselocale(utf8);
    int was_global = previous == LC_GLOBAL_LOCALE;
    int switched = MB_CUR_MAX == 4 && strcmp(nl_langinfo(CODESET), "UTF-8") == 0;
    int query = uselocale((locale_t)0) == utf8;
    wchar_t wc = 0;
    mbstate_t st = {0, 0};
    int decodes = mbrtowc(&wc, "\xc3\xa9", 2, &st) == 2 && wc == 0xE9;
    uselocale(LC_GLOBAL_LOCALE);
    int restored = MB_CUR_MAX == 1 && strcmp(nl_langinfo(CODESET), "UTF-8") != 0;
    /* Changing only LC_CTYPE of a copy leaves the original alone. */
    locale_t copy = duplocale(utf8);
    locale_t c_ctype = newlocale(LC_CTYPE_MASK, "C", copy);
    int partial = c_ctype == copy && strcmp(nl_langinfo_l(CODESET, c_ctype), "UTF-8") != 0 &&
                  strcmp(nl_langinfo_l(CODESET, utf8), "UTF-8") == 0;
    freelocale(c_ctype);
    freelocale(utf8);
    check(created && bad_name && was_global && switched && query && decodes && restored && partial,
          "locale objects: newlocale, uselocale, duplocale, nl_langinfo_l");
}

static int g_exit_order[64];
static int g_exit_count;
static void exit_a(void* arg) { g_exit_order[g_exit_count++] = (int)(intptr_t)arg; }
static void exit_b(void) { g_exit_order[g_exit_count++] = 3; }

/* FD_CLOEXEC: a child's execve closes flagged descriptors (git waits on
 * such a pipe to learn that its child started). */
static void test_cloexec(void) {
    int p[2] = { -1, -1 };
    int ok = pipe2(p, O_CLOEXEC) == 0 && fcntl(p[1], F_GETFD) == FD_CLOEXEC;
    int d = ok ? dup(p[1]) : -1;
    ok = ok && d >= 0 && fcntl(d, F_GETFD) == 0;
    if (d >= 0) close(d);
    int lock = open("/TMP/SYSTEST.CX", O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    ok = ok && lock >= 0 && fcntl(lock, F_GETFD) == FD_CLOEXEC && (fcntl(lock, F_GETFL) & O_CLOEXEC) == 0;
    if (lock >= 0) close(lock);
    unlink("/TMP/SYSTEST.CX");
    if (!ok) {
        check(0, "FD_CLOEXEC descriptors close on execve");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char* argv[] = {"sleep", "3", NULL};
        execv("/USR/BIN/SLEEP.BIN", argv);
        _exit(127);
    }
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    int eof = 0;
    char c;
    for (int i = 0; i < 100 && !eof; i++) {    /* about 1 s; the child sleeps 3 */
        if (read(p[0], &c, 1) == 0) eof = 1;
        else usleep(10000);
    }
    int status;
    if (pid > 0) waitpid(pid, &status, 0);
    close(p[0]);
    check(pid > 0 && eof, "FD_CLOEXEC descriptors close on execve");
}

/* Allocation alignment, exit handlers and the newer string functions. */
static void test_libc_additions(void) {
    void* p16 = malloc(24);
    void* p64 = aligned_alloc(64, 100);
    void* pm = NULL;
    int aligned = ((uintptr_t)p16 % 16) == 0 && ((uintptr_t)p64 % 64) == 0 &&
                  posix_memalign(&pm, 256, 10) == 0 && ((uintptr_t)pm % 256) == 0 &&
                  posix_memalign(&pm, 3, 10) == EINVAL;
    free(p16);
    free(p64);
    free(pm);
    check(aligned, "malloc 16-byte alignment, aligned_alloc, posix_memalign");

    int pid = fork();
    if (pid == 0) {
        __cxa_atexit(exit_a, (void*)1, NULL);
        atexit(exit_b);
        __cxa_atexit(exit_a, (void*)2, NULL);
        for (int i = 0; i < 40; i++) atexit(exit_b);   /* more than one block */
        g_exit_count = 0;
        __cxa_finalize(NULL);
        _exit(g_exit_count == 43 && g_exit_order[0] == 3 && g_exit_order[40] == 2 &&
              g_exit_order[41] == 3 && g_exit_order[42] == 1 ? 0 : 1);
    }
    int status = -1;
    check(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "atexit/__cxa_atexit: unlimited, newest first");

    char buf[8], path[] = "/usr/lib/libc.a", path2[] = "/usr/lib/";
    int strings = strlcpy(buf, "abcdefghij", sizeof(buf)) == 10 && strcmp(buf, "abcdefg") == 0 &&
                  strnlen("abc", 2) == 2 && memmem("hello", 5, "ll", 2) != NULL &&
                  strcasestr("Hello World", "WORLD") != NULL && strcmp(basename(path), "libc.a") == 0 &&
                  strcmp(dirname(path2), "/usr") == 0 && strtoimax("-42", NULL, 10) == -42 &&
                  toupper('q') == 'Q' && (toupper)('q') == 'Q' && isblank('\t') && div(7, -2).quot == -3 &&
                  strcmp(strsignal(SIGINT), "Interrupt") == 0;
    check(strings, "strlcpy, memmem, basename/dirname, ctype functions, strtoimax");
    check(getppid() >= 1, "getppid");
}

static void test_eventfd_epoll(void) {
    eventfd_t v = 0;
    int e = eventfd(3, EFD_NONBLOCK);
    check(e >= 0 && eventfd_write(e, 4) == 0 && eventfd_read(e, &v) == 0 && v == 7,
          "eventfd adds writes and read returns the sum");
    errno = 0;
    check(eventfd_read(e, &v) == -1 && errno == EAGAIN, "empty non-blocking eventfd gives EAGAIN");
    close(e);

    e = eventfd(2, EFD_SEMAPHORE);
    int ok = e >= 0 && eventfd_read(e, &v) == 0 && v == 1 && eventfd_read(e, &v) == 0 && v == 1;
    struct pollfd pfd = { e, POLLIN, 0 };
    check(ok && poll(&pfd, 1, 0) == 0, "EFD_SEMAPHORE reads count down by one");
    pid_t child = fork();
    if (child == 0) {
        usleep(50000);
        _exit(eventfd_write(e, 5) == 0 ? 0 : 1);
    }
    int status = -1;
    ok = child > 0 && eventfd_read(e, &v) == 0 && v == 1;
    ok = child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0 && ok;
    check(ok, "blocking eventfd read wakes on a forked child's write");
    close(e);

    int ep = epoll_create1(EPOLL_CLOEXEC);
    int fds[2];
    e = eventfd(0, EFD_NONBLOCK);
    ok = ep >= 0 && e >= 0 && pipe(fds) == 0;
    struct epoll_event ev = { EPOLLIN, { .u64 = 0x1122334455667788ull } }, out[4];
    ok = ok && epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev) == 0;
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = fds[0];
    ok = ok && epoll_ctl(ep, EPOLL_CTL_ADD, fds[0], &ev) == 0;
    errno = 0;
    check(ok && epoll_ctl(ep, EPOLL_CTL_ADD, e, &ev) == -1 && errno == EEXIST, "epoll_ctl adds, refuses duplicates");
    check(epoll_wait(ep, out, 4, 0) == 0, "epoll_wait with nothing ready returns 0");
    unsigned int t0;
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int n = epoll_wait(ep, out, 4, 60);
    clock_gettime(CLOCK_MONOTONIC, &b);
    t0 = (unsigned int)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
    check(n == 0 && t0 >= 50, "epoll_wait times out");
    eventfd_write(e, 1);
    n = epoll_wait(ep, out, 4, 1000);
    check(n == 1 && out[0].events == EPOLLIN && out[0].data.u64 == 0x1122334455667788ull,
          "epoll_wait reports a ready eventfd with its data");
    check(epoll_wait(ep, out, 4, 0) == 1, "level-triggered entries are reported again");
    eventfd_read(e, &v);
    write(fds[1], "x", 1);
    n = epoll_wait(ep, out, 4, 0);
    ok = n == 1 && out[0].data.fd == fds[0] && epoll_wait(ep, out, 4, 0) == 0;
    check(ok, "edge-triggered entries are reported once per change");
    pfd.fd = ep; pfd.events = POLLIN; pfd.revents = 0;
    ok = poll(&pfd, 1, 0) == 0;
    eventfd_write(e, 1);
    check(ok && poll(&pfd, 1, 0) == 1, "poll reports an epoll descriptor with ready entries");
    eventfd_read(e, &v);
    ev.events = EPOLLIN | EPOLLONESHOT;
    ok = epoll_ctl(ep, EPOLL_CTL_DEL, fds[0], 0) == 0 && epoll_ctl(ep, EPOLL_CTL_ADD, fds[0], &ev) == 0 &&
         epoll_wait(ep, out, 4, 0) == 1 && epoll_wait(ep, out, 4, 0) == 0 &&
         epoll_ctl(ep, EPOLL_CTL_MOD, fds[0], &ev) == 0 && epoll_wait(ep, out, 4, 0) == 1;
    check(ok, "EPOLLONESHOT disarms until EPOLL_CTL_MOD");
    close(fds[0]);
    close(fds[1]);
    check(epoll_wait(ep, out, 4, 0) == 0, "closed descriptors leave the set");
    int many = 0;
    int extra[40];
    for (int i = 0; i < 40; i++) {
        extra[i] = eventfd(1, 0);
        struct epoll_event x = { EPOLLIN, { .fd = extra[i] } };
        if (extra[i] >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, extra[i], &x) == 0) many++;
    }
    struct epoll_event big[64];
    check(many == 40 && epoll_wait(ep, big, 64, 0) == 40, "an epoll set grows past its first allocation");
    for (int i = 0; i < 40; i++) close(extra[i]);
    close(e);
    close(ep);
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
    test_console_dup();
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
    test_strftime();
    test_errno();
    test_rename();
    test_truncate();
    test_stdio();
    test_math();
    test_math_c99();
    test_wide_chars();
    test_locale_objects();
    test_libc_additions();
    test_cloexec();
    test_fenv();
    test_long_path();
    test_dev_random();
    test_mprotect();
    test_mmap_file();
    test_signals();
    test_record_locks();
    test_shared_offsets();
    test_shared_status_flags();
    test_flock();
    test_eventfd_epoll();
    test_shell();
    printf("systest: %d failed\n", g_failed);
    return g_failed ? 1 : 0;
}
