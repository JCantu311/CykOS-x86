#ifndef _ERRNO_H
#define _ERRNO_H

#ifdef __cplusplus
extern "C" {
#endif

/* The calling thread's errno. The symbol errno itself is the first
 * thread's (programs built before threads existed still link). */
extern int errno;
int* __errno_location(void);
#define errno (*__errno_location())

#include <cykos/errno.h>

#ifdef _GNU_SOURCE
extern char* program_invocation_name;
extern char* program_invocation_short_name;
#endif

#ifdef __cplusplus
}
#endif

#endif
