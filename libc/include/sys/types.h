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
typedef unsigned int   useconds_t;
typedef unsigned int   id_t;      /* a pid_t, uid_t or gid_t */
typedef int            key_t;

/* BSD names, which other C libraries also define here. */
typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
typedef unsigned char  u_int8_t;
typedef unsigned short u_int16_t;
typedef unsigned int   u_int32_t;
typedef unsigned long long u_int64_t;
typedef char*          caddr_t;
typedef int            daddr_t;

#ifdef __cplusplus
}
#endif

#endif
