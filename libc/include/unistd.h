#ifndef _UNISTD_H
#define _UNISTD_H

#ifdef __cplusplus
extern "C" {
#endif

#include "sys/types.h"
#include "stdint.h"
#include "sys/stat.h"
#include "ctype.h"
#include "errno.h"
#include "fcntl.h"
#include "stdarg.h"
#include "stdbool.h"
#include "stddef.h"
#include "stdio.h"
#include "stdlib.h"
#include "string.h"

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

ssize_t read(int fd, void* buf, size_t count);
ssize_t write(int fd, const void* buf, size_t count);
/* Read or write at `offset` without moving the file position (emulated with
 * lseek: not atomic against another user of the same descriptor). */
ssize_t pread(int fd, void* buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void* buf, size_t count, off_t offset);
int close(int fd);
off_t lseek(int fd, off_t offset, int whence);
int unlink(const char* pathname);
int rmdir(const char* pathname);
int chdir(const char* path);
char* getcwd(char* buf, size_t size);
void* sbrk(intptr_t increment);
int brk(void* addr);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned int usec);
unsigned int alarm(unsigned int seconds);
int getpagesize(void);
int isatty(int fd);
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

int fsync(int fd);
int fdatasync(int fd);
void sync(void);
int getentropy(void* buffer, size_t length);
pid_t tcgetpgrp(int fd);
int tcsetpgrp(int fd, pid_t pgrp);
ssize_t readlink(const char* pathname, char* buf, size_t bufsiz);
int symlink(const char* target, const char* linkpath);
int link(const char* oldpath, const char* newpath);
pid_t getpid(void);
void _exit(int status) __attribute__((noreturn));
pid_t fork(void);
int execve(const char* pathname, char* const argv[], char* const envp[]);
int execv(const char* pathname, char* const argv[]);
int execvp(const char* file, char* const argv[]);
int execl(const char* pathname, const char* arg, ...);
int execlp(const char* file, const char* arg, ...);
long pathconf(const char* path, int name);
long fpathconf(int fd, int name);
long sysconf(int name);
size_t confstr(int name, char* buf, size_t len);

#define _PC_LINK_MAX           0
#define _PC_MAX_CANON          1
#define _PC_MAX_INPUT          2
#define _PC_NAME_MAX           3
#define _PC_PATH_MAX           4
#define _PC_PIPE_BUF           5
#define _SC_ARG_MAX            0
#define _SC_CHILD_MAX          1
#define _SC_CLK_TCK            2
#define _SC_OPEN_MAX           4
#define _SC_PAGESIZE           30
#define _SC_PAGE_SIZE          _SC_PAGESIZE
#define _SC_NGROUPS_MAX        3
#define _SC_STREAM_MAX         5
#define _SC_TZNAME_MAX         6
#define _SC_VERSION            29
#define _SC_LINE_MAX           43
#define _SC_IOV_MAX            60
#define _SC_THREADS            67
#define _SC_THREAD_SAFE_FUNCTIONS 68
#define _SC_GETGR_R_SIZE_MAX   69
#define _SC_GETPW_R_SIZE_MAX   70
#define _SC_LOGIN_NAME_MAX     71
#define _SC_TTY_NAME_MAX       72
#define _SC_THREAD_DESTRUCTOR_ITERATIONS 73
#define _SC_THREAD_KEYS_MAX    74
#define _SC_THREAD_STACK_MIN   75
#define _SC_THREAD_THREADS_MAX 76
#define _SC_NPROCESSORS_CONF   83
#define _SC_NPROCESSORS_ONLN   84
#define _SC_PHYS_PAGES         85
#define _SC_AVPHYS_PAGES       86
#define _SC_SEM_NSEMS_MAX      122
#define _SC_MONOTONIC_CLOCK    149
#define _SC_HOST_NAME_MAX      180

/* POSIX options this system provides. */
#define _POSIX_VERSION          200809L
#define _POSIX_THREADS          200809L
#define _POSIX_THREAD_SAFE_FUNCTIONS 200809L
#define _POSIX_SEMAPHORES       200809L
#define _POSIX_TIMEOUTS         200809L
#define _POSIX_SPIN_LOCKS       200809L
#define _POSIX_BARRIERS         200809L
#define _POSIX_READER_WRITER_LOCKS 200809L
#define _POSIX_MONOTONIC_CLOCK  200809L
#define _POSIX_CLOCK_SELECTION  200809L
#define _CS_PATH               0   /* confstr(): PATH that finds the standard utilities */
int pipe(int pipefd[2]);
int dup(int oldfd);
int dup2(int oldfd, int newfd);
pid_t gettid(void);
int dup3(int oldfd, int newfd, int flags);
int pipe2(int pipefd[2], int flags);
int ftruncate(int fd, off_t length);
int truncate(const char* path, off_t length);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int setuid(uid_t uid);
int setgid(gid_t gid);
/* CykOS keeps one user and group identity, with no separate effective,
 * real or saved IDs: these set that identity, as setuid/setgid do (an
 * argument of -1 leaves it). */
int seteuid(uid_t uid);
int setegid(gid_t gid);
int setreuid(uid_t ruid, uid_t euid);
int setregid(gid_t rgid, gid_t egid);
int setresuid(uid_t ruid, uid_t euid, uid_t suid);
int setresgid(gid_t rgid, gid_t egid, gid_t sgid);
int getresuid(uid_t* ruid, uid_t* euid, uid_t* suid);
int getresgid(gid_t* rgid, gid_t* egid, gid_t* sgid);

/* Process groups and sessions (each process leads its own; see
 * libc/src/process_groups.c). */
pid_t getpgrp(void);
pid_t getpgid(pid_t pid);
int setpgid(pid_t pid, pid_t pgid);
pid_t setsid(void);
pid_t getsid(pid_t pid);
int group_member(gid_t gid);                 /* GNU */
char* getpass(const char* prompt);           /* legacy */
char* getlogin(void);

pid_t getppid(void);
int   gethostname(char* name, size_t len);
char* ttyname(int fd);
int   ttyname_r(int fd, char* buf, size_t buflen);
int   faccessat(int dirfd, const char* path, int mode, int flags);
int   unlinkat(int dirfd, const char* path, int flags);
ssize_t readlinkat(int dirfd, const char* path, char* buf, size_t bufsiz);
int   fchdir(int fd);
int   pause(void);
int   nice(int inc);

/* Command-line options (POSIX puts these here; <getopt.h> adds getopt_long). */
extern char* optarg;
extern int optind, opterr, optopt;
int   getopt(int argc, char* const argv[], const char* optstring);

#ifdef __cplusplus
}
#endif

#endif
