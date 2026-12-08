#ifndef _SYS_TYPES_H
#define _SYS_TYPES_H

#include <cykos/pthreadtypes.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef __SIZE_TYPE__  size_t;
typedef int            ssize_t;
typedef int            off_t;
typedef int            pid_t;
typedef unsigned int   mode_t;
typedef unsigned int   uid_t;
typedef unsigned int   gid_t;
typedef unsigned int   dev_t;
typedef unsigned int   ino_t;
typedef unsigned int   nlink_t;
typedef int            time_t;
typedef long           suseconds_t;
typedef unsigned int   blksize_t;
typedef unsigned int   blkcnt_t;

#ifdef __cplusplus
}
#endif

#endif
