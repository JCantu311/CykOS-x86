#ifndef _PTY_H
#define _PTY_H

#include <termios.h>
#include <sys/ioctl.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opens a pseudo-terminal pair, optionally setting the slave's attributes
 * and window size, and stores the name of the slave in `name` when given. */
int openpty(int* amaster, int* aslave, char* name, const struct termios* termp,
            const struct winsize* winp);
/* Makes `fd` the caller's terminal: the session leader on it, and its
 * standard input, output and error. Closes fd. */
int login_tty(int fd);
/* openpty, then fork: the child runs on the slave (login_tty) and gets 0,
 * the parent gets the child's pid and the master in *amaster. */
pid_t forkpty(int* amaster, char* name, const struct termios* termp, const struct winsize* winp);

#ifdef __cplusplus
}
#endif

#endif /* _PTY_H */
