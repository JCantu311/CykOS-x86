#ifndef _SYS_FILE_H
#define _SYS_FILE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <fcntl.h>

/* BSD advisory file locks. The kernel has no file locking, so flock()
 * always fails with ENOSYS; programs that only lock to coordinate with
 * other processes can treat that as "locking unavailable". */
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

int flock(int fd, int operation);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_FILE_H */
