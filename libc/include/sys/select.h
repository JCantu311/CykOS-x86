#ifndef _SYS_SELECT_H
#define _SYS_SELECT_H

#include <sys/types.h>
#include <sys/time.h>

/* Descriptors are numbered 0..34 (three standard streams plus 32 others). */
#define FD_SETSIZE 64

typedef struct {
    unsigned int fds_bits[FD_SETSIZE / 32];
} fd_set;

#define FD_ZERO(set)   do { unsigned int __i; for (__i = 0; __i < FD_SETSIZE / 32; __i++) \
                            (set)->fds_bits[__i] = 0; } while (0)
#define FD_SET(fd, set)   ((set)->fds_bits[(unsigned int)(fd) / 32u] |= (1u << ((unsigned int)(fd) % 32u)))
#define FD_CLR(fd, set)   ((set)->fds_bits[(unsigned int)(fd) / 32u] &= ~(1u << ((unsigned int)(fd) % 32u)))
#define FD_ISSET(fd, set) (((set)->fds_bits[(unsigned int)(fd) / 32u] & (1u << ((unsigned int)(fd) % 32u))) != 0)

#ifdef __cplusplus
extern "C" {
#endif
int select(int nfds, fd_set* readfds, fd_set* writefds,
           fd_set* exceptfds, struct timeval* timeout);
#ifdef __cplusplus
}
#endif

#endif
