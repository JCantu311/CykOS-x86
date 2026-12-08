#ifndef _STDDEF_H
#define _STDDEF_H

/* The basic types come from the compiler, so they match its ABI (and C++
 * name mangling) whichever compiler builds the program. */

#ifndef NULL
#ifdef __cplusplus
#define NULL __null
#else
#define NULL ((void*)0)
#endif
#endif

typedef __SIZE_TYPE__    size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#ifndef __cplusplus
/* A UTF-32 code point. wchar_t is a keyword in C++. */
typedef __WCHAR_TYPE__   wchar_t;
#endif

typedef struct {
    long long __max_align_ll __attribute__((__aligned__(__alignof__(long long))));
    long double __max_align_ld __attribute__((__aligned__(__alignof__(long double))));
} max_align_t;

#define offsetof(type, member) __builtin_offsetof(type, member)

#endif
