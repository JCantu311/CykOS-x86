#ifndef _FCNTL_H
#define _FCNTL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/types.h>

#define O_RDONLY    0x0000
#define O_WRONLY    0x0001
#define O_RDWR      0x0002
#define O_ACCMODE   0x0003

#define O_CREAT     0x0040
#define O_EXCL      0x0080
#define O_NOCTTY    0x0100  /* opening a terminal does not make it the controlling one */
#define O_TRUNC     0x0200
#define O_APPEND    0x0400
#define O_NONBLOCK  0x0800
#define O_CLOEXEC   0x80000
/* Synchronous I/O (Linux values). Accepted, but the kernel does not yet
 * write through for them: call fsync() to make data durable. */
#define O_DSYNC     0x1000
#define O_SYNC      0x101000
#define O_RSYNC     O_SYNC

#define F_DUPFD     0
#define F_GETFD     1
#define F_SETFD     2
#define F_GETFL     3
#define F_SETFL     4
#define F_GETLK     5
#define F_SETLK     6
#define F_SETLKW    7
#define F_DUPFD_CLOEXEC 1030
/* File seals, for memfd_create(MFD_ALLOW_SEALING) descriptors (Linux values). */
#define F_ADD_SEALS 1033
#define F_GET_SEALS 1034
#define F_SEAL_SEAL   0x0001  /* no more seals */
#define F_SEAL_SHRINK 0x0002  /* the size may not shrink */
#define F_SEAL_GROW   0x0004  /* the size may not grow */
#define F_SEAL_WRITE  0x0008  /* no writes; fails with EBUSY while a writable mapping exists */
#define FD_CLOEXEC  1

#define F_RDLCK     0
#define F_WRLCK     1
#define F_UNLCK     2

struct flock {
    short l_type;
    short l_whence;
    off_t l_start;
    off_t l_len;
    pid_t l_pid;
};

int open(const char* pathname, int flags, ...);
int creat(const char* pathname, mode_t mode);
int fcntl(int fd, int cmd, ...);

#define O_DIRECTORY 0x10000
#define O_NOFOLLOW  0x20000

/* The *at() functions accept AT_FDCWD or an absolute path; CykOS does not
 * record the paths of open directories, so other descriptors give ENOTSUP. */
#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR        0x200
#define AT_SYMLINK_FOLLOW   0x400
#define AT_EACCESS          0x200
int openat(int dirfd, const char* path, int flags, ...);

#ifdef __cplusplus
}
#endif

#endif
