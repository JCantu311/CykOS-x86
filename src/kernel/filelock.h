#ifndef CYKOS_FILELOCK_H
#define CYKOS_FILELOCK_H

/* Advisory file locks: POSIX record locks (fcntl F_GETLK, F_SETLK,
 * F_SETLKW) and BSD whole-file locks (flock). The two kinds never conflict
 * with each other, as on Linux.
 *
 * A lock belongs to a process and covers a byte range of a file, named by
 * its absolute path (the kernel's open files are named by path). Read locks
 * of different processes may overlap; a write lock excludes every other
 * process's lock on its bytes. Locks of one process never conflict with
 * each other: a new lock replaces the process's own lock on the same bytes.
 * Closing any descriptor of a file drops the process's locks on that file,
 * and a process loses all its locks when it ends (POSIX).
 *
 * A flock() lock covers the whole file and belongs to an open file
 * description instead of a process: descriptors copied from one open() by
 * dup or fork share it, and it ends when the last of them closes. */

#define FILELOCK_READ   0   /* F_RDLCK */
#define FILELOCK_WRITE  1   /* F_WRLCK */
#define FILELOCK_UNLOCK 2   /* F_UNLCK */

#define FILELOCK_POSIX 0    /* fcntl record lock: `pid` is the owning process */
#define FILELOCK_FLOCK 1    /* flock lock: `pid` is the open file description's token */

/* A byte range: start and end inclusive. end 0xFFFFFFFF reaches past the
 * end of the file, however it grows (a length of 0). */
typedef struct {
    int type;
    unsigned int start;
    unsigned int end;
    unsigned int pid;   /* owner: a process id, or a token for FILELOCK_FLOCK */
    int kind;           /* FILELOCK_POSIX or FILELOCK_FLOCK */
} filelock_range_t;

/* The first lock of the same kind and another owner that conflicts with
 * `want` on `path`, copied into `found`: 1 if there is one, else 0. */
int filelock_test(const char* path, const filelock_range_t* want, filelock_range_t* found);

/* Sets, or with FILELOCK_UNLOCK removes, want->pid's lock on the range.
 * -EAGAIN when another owner holds a conflicting lock, -ENOMEM when the
 * table cannot grow; 0 when done. */
int filelock_set(const char* path, const filelock_range_t* want);

/* Drops every POSIX lock `pid` holds on `path` (a descriptor of it was
 * closed), or on every file when `path` is null (the process ended). */
void filelock_release(const char* path, unsigned int pid);

/* Drops the flock() locks of the open file description `token` (its last
 * descriptor was closed). */
void filelock_release_flock(unsigned int token);

/* A file or a directory above it was renamed: its locks follow. */
void filelock_rename(const char* from, const char* to);

#endif
