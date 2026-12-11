#ifndef _SYS_FILE_H
#define _SYS_FILE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <fcntl.h>

/* BSD advisory whole-file locks, kept by the kernel. A lock belongs to the
 * open file description: descriptors copied by dup or fork share it, and it
 * is released when the last of them closes. flock() and fcntl() locks do
 * not interact (as on Linux). */
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

int flock(int fd, int operation);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_FILE_H */
