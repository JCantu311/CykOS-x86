#include <unistd.h>
#include <limits.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <stdarg.h>
#include "syscall.h"

ssize_t read(int fd, void* buf, size_t count) {
    int ret = __syscall3(SYS_READ, fd, (int)buf, (int)count);
    if (ret < 0) return __syscall_fail(ret, EIO);
    return ret;
}

ssize_t write(int fd, const void* buf, size_t count) {
    int ret = __syscall3(SYS_WRITE, fd, (int)buf, (int)count);
    if (ret < 0) return __syscall_fail(ret, EIO);
    return ret;
}

int open(const char* pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }
    int ret = __syscall3(SYS_OPEN, (int)pathname, flags, (int)mode);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return ret;
}

int close(int fd) {
    int ret = __syscall1(SYS_CLOSE, fd);
    if (ret < 0) return __syscall_fail(ret, EBADF);
    return 0;
}

off_t lseek(int fd, off_t offset, int whence) {
    int ret = __syscall3(SYS_LSEEK, fd, (int)offset, whence);
    if (ret < 0) return __syscall_fail(ret, ESPIPE);
    return (off_t)ret;
}

static ssize_t positioned_io(int fd, void* buf, size_t count, off_t offset, int writing) {
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    }
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;   /* ESPIPE for pipes and sockets */
    if (lseek(fd, offset, SEEK_SET) != offset) return -1;
    ssize_t n = writing ? write(fd, buf, count) : read(fd, buf, count);
    int saved_errno = errno;
    lseek(fd, saved, SEEK_SET);
    errno = saved_errno;
    return n;
}

ssize_t pread(int fd, void* buf, size_t count, off_t offset) {
    return positioned_io(fd, buf, count, offset, 0);
}

ssize_t pwrite(int fd, const void* buf, size_t count, off_t offset) {
    return positioned_io(fd, (void*)buf, count, offset, 1);
}

int unlink(const char* pathname) {
    int ret = __syscall1(SYS_UNLINK, (int)pathname);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return 0;
}

int rmdir(const char* pathname) {
    int ret = __syscall1(SYS_RMDIR, (int)pathname);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return 0;
}

int chdir(const char* path) {
    int ret = __syscall1(SYS_CHDIR, (int)path);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return 0;
}

char* getcwd(char* buf, size_t size) {
    /* Linux i386 getcwd returns the buffer address (which may have bit 31
     * set) on success, -errno on failure. */
    int ret = __syscall2(SYS_GETCWD, (int)buf, (int)size);
    if (__syscall_is_error(ret)) {
        __syscall_fail(ret, ERANGE);
        return NULL;
    }
    return buf;
}

int mkdir(const char* pathname, mode_t mode) {
    int ret = __syscall2(SYS_MKDIR, (int)pathname, (int)mode);
    if (ret < 0) return __syscall_fail(ret, EEXIST);
    return 0;
}

int stat(const char* path, struct stat* buf) {
    int ret = __syscall2(SYS_STAT, (int)path, (int)buf);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return 0;
}

int fstat(int fd, struct stat* buf) {
    int ret = __syscall2(SYS_FSTAT, fd, (int)buf);
    if (ret < 0) return __syscall_fail(ret, EBADF);
    return 0;
}

int lstat(const char* path, struct stat* buf) {
    return stat(path, buf);
}

uid_t getuid(void) { return (uid_t)__syscall0(SYS_GETUID); }
uid_t geteuid(void) { return getuid(); }
gid_t getgid(void) { return (gid_t)__syscall0(SYS_GETGID); }
gid_t getegid(void) { return getgid(); }

int setuid(uid_t uid) {
    int ret = __syscall1(SYS_SETUID, (int)uid);
    if (ret < 0) return __syscall_fail(ret, EPERM);
    return 0;
}

int setgid(gid_t gid) {
    int ret = __syscall1(SYS_SETGID, (int)gid);
    if (ret < 0) return __syscall_fail(ret, EPERM);
    return 0;
}

/* One identity: the first ID given that is not -1 is the one set, and
 * every ID given must be that one or -1. */
static int set_one_id(int (*set)(unsigned int), unsigned int a, unsigned int b, unsigned int c) {
    unsigned int pick = a != (unsigned int)-1 ? a : b != (unsigned int)-1 ? b : c;
    if (pick == (unsigned int)-1) return 0;
    if ((a != (unsigned int)-1 && a != pick) || (b != (unsigned int)-1 && b != pick) ||
        (c != (unsigned int)-1 && c != pick)) {
        errno = EPERM;
        return -1;
    }
    return set(pick);
}
static int set_uid_word(unsigned int id) { return setuid((uid_t)id); }
static int set_gid_word(unsigned int id) { return setgid((gid_t)id); }

int seteuid(uid_t uid) { return set_one_id(set_uid_word, uid, (uid_t)-1, (uid_t)-1); }
int setegid(gid_t gid) { return set_one_id(set_gid_word, gid, (gid_t)-1, (gid_t)-1); }
int setreuid(uid_t r, uid_t e) { return set_one_id(set_uid_word, r, e, (uid_t)-1); }
int setregid(gid_t r, gid_t e) { return set_one_id(set_gid_word, r, e, (gid_t)-1); }
int setresuid(uid_t r, uid_t e, uid_t s) { return set_one_id(set_uid_word, r, e, s); }
int setresgid(gid_t r, gid_t e, gid_t s) { return set_one_id(set_gid_word, r, e, s); }

int getresuid(uid_t* r, uid_t* e, uid_t* s) {
    uid_t u = getuid();
    if (r) *r = u;
    if (e) *e = u;
    if (s) *s = u;
    return 0;
}

int getresgid(gid_t* r, gid_t* e, gid_t* s) {
    gid_t g = getgid();
    if (r) *r = g;
    if (e) *e = g;
    if (s) *s = g;
    return 0;
}

int chmod(const char* path, mode_t mode) {
    int ret = __syscall2(SYS_CHMOD, (int)path, (int)mode);
    if (ret < 0) return __syscall_fail(ret, EPERM);
    return 0;
}

int fchmod(int fd, mode_t mode) {
    (void)mode;
    if (fd < 0) { errno = EBADF; return -1; }
    return 0;
}

int fchown(int fd, uid_t owner, gid_t group) {
    (void)owner; (void)group;
    if (fd < 0) { errno = EBADF; return -1; }
    return 0;
}

mode_t umask(mode_t mask) {
    return (mode_t)__syscall1(SYS_UMASK, (int)mask);
}

int chown(const char* path, uid_t owner, gid_t group) {
    int ret = __syscall3(SYS_CHOWN, (int)path, (int)owner, (int)group);
    if (ret < 0) return __syscall_fail(ret, EPERM);
    return 0;
}

int access(const char* path, int mode) {
    int ret = __syscall2(SYS_ACCESS, (int)path, mode);
    if (ret < 0) return __syscall_fail(ret, EACCES);
    return 0;
}

void* sbrk(intptr_t increment) {
    int ret = __syscall1(SYS_SBRK, (int)increment);
    if (ret == -1) {
        errno = ENOMEM;
        return (void*)-1;
    }
    return (void*)ret;
}

int brk(void* addr) {
    int ret = __syscall1(SYS_BRK, (int)addr);
    if (ret == -1) {
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

unsigned int sleep(unsigned int seconds) {
    __syscall1(SYS_SLEEP, (int)seconds);
    return 0;
}

int usleep(unsigned int usec) {
    /* Millisecond sleep (SYS_MSLEEP); this used to round every request up
     * to whole seconds. */
    if (usec > 0) {
        __syscall1(186 /* SYS_MSLEEP */, (int)((usec + 999u) / 1000u));
    }
    return 0;
}

unsigned int alarm(unsigned int seconds) {
    (void)seconds;
    return 0;
}

int getpagesize(void) {
    return 4096;
}

ssize_t readlink(const char* pathname, char* buf, size_t bufsiz) {
    (void)pathname; (void)buf; (void)bufsiz;
    errno = EINVAL;
    return -1;
}

int symlink(const char* target, const char* linkpath) {
    (void)target; (void)linkpath;
    errno = ENOSYS;
    return -1;
}

int link(const char* oldpath, const char* newpath) {
    (void)oldpath; (void)newpath;
    errno = ENOSYS;
    return -1;
}

int isatty(int fd) {
    /* A descriptor is a terminal when the terminal accepts TCGETS. */
    unsigned char termios_buf[36]; /* struct termios */
    int ret = __syscall3(54 /* ioctl */, fd, 0x5401 /* TCGETS */, (int)termios_buf);
    if (ret < 0) {
        errno = ret == -EBADF ? EBADF : ENOTTY;
        return 0;
    }
    return 1;
}

pid_t getpid(void) {
    return (pid_t)__syscall0(SYS_GETPID);
}

void _exit(int status) {
    __syscall1(SYS_EXIT, status);
    for (;;) asm volatile("hlt");
}

/* pthread_atfork handlers (pthread.c): phase 0 prepare, 1 parent, 2 child. */
void (*__cykos_atfork)(int phase);

void __stdio_fork(int phase);
void __malloc_fork(int phase);

pid_t fork(void) {
    if (__cykos_atfork) __cykos_atfork(0);
    __stdio_fork(0);
    __malloc_fork(0);
    int ret = __syscall0(SYS_FORK);
    int phase = ret == 0 ? 2 : 1;
    __malloc_fork(phase);
    __stdio_fork(phase);
    if (__cykos_atfork) __cykos_atfork(phase);
    if (ret < 0) return __syscall_fail(ret, EAGAIN);
    return (pid_t)ret;
}

int execve(const char* pathname, char* const argv[], char* const envp[]) {
    int ret = __syscall3(SYS_EXECVE, (int)pathname, (int)argv, (int)envp);
    if (ret < 0) return __syscall_fail(ret, ENOENT);
    return ret;
}

int execv(const char* pathname, char* const argv[]) {
    return execve(pathname, argv, environ);
}

/* Searches PATH. CykOS executables are conventionally named NAME.BIN, so
 * each directory is tried with the name as given and then with ".BIN". */
int execvp(const char* file, char* const argv[]) {
    if (!file || !file[0]) { errno = ENOENT; return -1; }
    if (strchr(file, '/')) return execve(file, argv, environ);
    const char* path_env = getenv("PATH");
    if (!path_env) path_env = "/USR/BIN:/BIN";
    size_t file_len = strlen(file);
    int saw_eacces = 0;
    for (const char* p = path_env; ; ) {
        const char* colon = strchr(p, ':');
        size_t dir_len = colon ? (size_t)(colon - p) : strlen(p);
        char candidate[PATH_MAX];
        if (dir_len == 0) { candidate[0] = '.'; dir_len = 1; } else memcpy(candidate, p, dir_len);
        if (dir_len + 1 + file_len + 4 < sizeof(candidate)) {
            candidate[dir_len] = '/';
            memcpy(candidate + dir_len + 1, file, file_len + 1);
            execve(candidate, argv, environ);
            if (errno == EACCES || errno == ENOEXEC) saw_eacces = errno;
            memcpy(candidate + dir_len + 1 + file_len, ".BIN", 5);
            execve(candidate, argv, environ);
            if (errno == EACCES || errno == ENOEXEC) saw_eacces = errno;
        }
        if (!colon) break;
        p = colon + 1;
    }
    errno = saw_eacces ? saw_eacces : ENOENT;
    return -1;
}

int execl(const char* pathname, const char* arg, ...) {
    char* argv[64];
    va_list ap;
    va_start(ap, arg);
    int i = 0;
    argv[i++] = (char*)arg;
    while (i < 63 && (argv[i] = va_arg(ap, char*)) != NULL) i++;
    argv[i] = NULL;
    va_end(ap);
    return execve(pathname, argv, environ);
}

int execlp(const char* file, const char* arg, ...) {
    char* argv[64];
    va_list ap;
    va_start(ap, arg);
    int i = 0;
    argv[i++] = (char*)arg;
    while (i < 63 && (argv[i] = va_arg(ap, char*)) != NULL) i++;
    argv[i] = NULL;
    va_end(ap);
    return execvp(file, argv);
}

long pathconf(const char* path, int name) {
    (void)path;
    switch (name) {
        case _PC_PATH_MAX: return PATH_MAX;
        case _PC_NAME_MAX: return 127;
        case _PC_PIPE_BUF: return 4096;
        default: return 256;
    }
}

long fpathconf(int fd, int name) {
    (void)fd;
    return pathconf("/", name);
}

long sysconf(int name) {
    switch (name) {
        case _SC_PAGESIZE: return 4096;
        case _SC_OPEN_MAX: return 64;   /* the kernel allows descriptors 0..63 */
        case _SC_CLK_TCK:  return 100;
        case _SC_ARG_MAX:  return 16384;
        case _SC_NPROCESSORS_CONF:
        case _SC_NPROCESSORS_ONLN: return 1;
        case _SC_PHYS_PAGES:
        case _SC_AVPHYS_PAGES: {
            unsigned int pages[2];
            if (__syscall1(SYS_MEMINFO, (int)pages) != 0) return -1;
            return (long)(name == _SC_PHYS_PAGES ? pages[0] : pages[1]);
        }
        case _SC_CHILD_MAX: return 60;
        case _SC_NGROUPS_MAX: return 1;
        case _SC_STREAM_MAX: return 64;
        case _SC_TZNAME_MAX: return 6;
        case _SC_VERSION:
        case _SC_THREADS:
        case _SC_THREAD_SAFE_FUNCTIONS:
        case _SC_MONOTONIC_CLOCK: return 200809L;
        case _SC_LINE_MAX: return 2048;
        case _SC_IOV_MAX: return 1024;
        case _SC_GETGR_R_SIZE_MAX:
        case _SC_GETPW_R_SIZE_MAX: return 1024;
        case _SC_LOGIN_NAME_MAX: return 32;
        case _SC_TTY_NAME_MAX: return 32;
        case _SC_THREAD_DESTRUCTOR_ITERATIONS: return 4;
        case _SC_THREAD_KEYS_MAX: return 128;
        case _SC_THREAD_STACK_MIN: return 16384;
        case _SC_THREAD_THREADS_MAX: return 60;   /* the kernel runs 64 tasks in all */
        case _SC_SEM_NSEMS_MAX: return 0x7FFFFFFF;
        case _SC_HOST_NAME_MAX: return 64;
        default:
            errno = EINVAL;
            return -1;
    }
}

int pipe(int pipefd[2]) {
    int ret = __syscall1(SYS_PIPE, (int)pipefd);
    if (ret < 0) return __syscall_fail(ret, EMFILE);
    return 0;
}

pid_t gettid(void) {
    return (pid_t)__syscall0(SYS_GETTID);
}

/* pipe() with O_CLOEXEC and O_NONBLOCK applied to both ends. */
int pipe2(int pipefd[2], int flags) {
    if (flags & ~(O_CLOEXEC | O_NONBLOCK)) {
        errno = EINVAL;
        return -1;
    }
    if (pipe(pipefd) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        if (flags & O_CLOEXEC) fcntl(pipefd[i], F_SETFD, FD_CLOEXEC);
        if (flags & O_NONBLOCK) fcntl(pipefd[i], F_SETFL, fcntl(pipefd[i], F_GETFL) | O_NONBLOCK);
    }
    return 0;
}

int dup3(int oldfd, int newfd, int flags) {
    if (oldfd == newfd || (flags & ~O_CLOEXEC)) {
        errno = EINVAL;
        return -1;
    }
    if (dup2(oldfd, newfd) < 0) return -1;
    if (flags & O_CLOEXEC) fcntl(newfd, F_SETFD, FD_CLOEXEC);
    return newfd;
}

int dup(int oldfd) {
    int ret = __syscall1(SYS_DUP, oldfd);
    if (ret < 0) return __syscall_fail(ret, EBADF);
    return ret;
}

int dup2(int oldfd, int newfd) {
    int ret = __syscall2(SYS_DUP2, oldfd, newfd);
    if (ret < 0) return __syscall_fail(ret, EBADF);
    return ret;
}

pid_t waitpid(pid_t pid, int* status, int options) {
    int ret = __syscall3(SYS_WAITPID, (int)pid, (int)status, options);
    if (ret < 0) return __syscall_fail(ret, ECHILD);
    return (pid_t)ret;
}

pid_t wait(int* status) {
    return waitpid(-1, status, 0);
}

size_t confstr(int name, char* buf, size_t len) {
    const char* value;
    switch (name) {
        case _CS_PATH: value = "/USR/BIN:/BIN"; break;
        default: errno = EINVAL; return 0;
    }
    size_t need = strlen(value) + 1;
    if (buf && len > 0) {
        size_t n = need < len ? need : len;
        memcpy(buf, value, n - 1);
        buf[n - 1] = '\0';
    }
    return need;
}

#include <string.h>
#include <sys/utsname.h>

int gethostname(char* name, size_t len) {
    struct utsname u;
    if (uname(&u) != 0) return -1;
    size_t n = strlen(u.nodename);
    if (n >= len) { errno = ENAMETOOLONG; return -1; }
    memcpy(name, u.nodename, n + 1);
    return 0;
}

/* Every terminal is reached through /dev/tty. */
int ttyname_r(int fd, char* buf, size_t buflen) {
    if (!isatty(fd)) return errno == EBADF ? EBADF : ENOTTY;
    if (buflen < sizeof("/dev/tty")) return ERANGE;
    memcpy(buf, "/dev/tty", sizeof("/dev/tty"));
    return 0;
}

char* ttyname(int fd) {
    static char name[16];
    int err = ttyname_r(fd, name, sizeof(name));
    if (err) { errno = err; return NULL; }
    return name;
}

int fchdir(int fd) {
    (void)fd;
    errno = ENOTSUP;
    return -1;
}

/* pause() is in signal.c. */

int nice(int inc) {
    (void)inc;
    return 0;
}

pid_t getppid(void) {
    return (pid_t)__syscall0(SYS_GETPPID);
}
