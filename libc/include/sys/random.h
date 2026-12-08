#ifndef _SYS_RANDOM_H
#define _SYS_RANDOM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <sys/types.h>

#define GRND_NONBLOCK 0x0001
#define GRND_RANDOM   0x0002

/* Cryptographically secure random bytes from the kernel. */
ssize_t getrandom(void* buffer, size_t length, unsigned int flags);

#ifdef __cplusplus
}
#endif

#endif
