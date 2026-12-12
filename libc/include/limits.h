#ifndef _LIMITS_H
#define _LIMITS_H

#define CHAR_BIT   8
#define MB_LEN_MAX 4    /* >= MB_CUR_MAX (4 in UTF-8 locales) */
#define SCHAR_MIN  (-128)
#define SCHAR_MAX  127
#define UCHAR_MAX  255
#define CHAR_MIN   SCHAR_MIN
#define CHAR_MAX   SCHAR_MAX

#define SHRT_MIN   (-32768)
#define SHRT_MAX   32767
#define USHRT_MAX  65535

#define INT_MIN    (-2147483647 - 1)
#define INT_MAX    2147483647
#define UINT_MAX   4294967295U

#define LONG_MIN   INT_MIN
#define LONG_MAX   INT_MAX
#define ULONG_MAX  UINT_MAX
#define SSIZE_MAX  LONG_MAX

#define LLONG_MIN  (-9223372036854775807LL - 1)
#define LLONG_MAX  9223372036854775807LL
#define ULLONG_MAX 18446744073709551615ULL

#define PATH_MAX             512   /* the kernel's VFS_PATH_MAX */
#define NAME_MAX             128
#define HOST_NAME_MAX        255
#define _POSIX_HOST_NAME_MAX 255
#define _POSIX_PATH_MAX      256

#endif /* _LIMITS_H */
