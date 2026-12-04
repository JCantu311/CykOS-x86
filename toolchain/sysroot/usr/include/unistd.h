#ifndef _UNISTD_H
#define _UNISTD_H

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
#define _CS_PATH               0   /* confstr(): PATH that finds the standard utilities */
int pipe(int pipefd[2]);
int dup(int oldfd);
int dup2(int oldfd, int newfd);
int ftruncate(int fd, off_t length);
int truncate(const char* path, off_t length);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int setuid(uid_t uid);
int setgid(gid_t gid);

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

#endif
