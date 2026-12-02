/* termios and ioctl: thin wrappers over the Linux-compatible ioctl syscall.
 * The terminal itself is implemented by the CykShell (src/user/terminal.rs). */
#include <termios.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include "syscall.h"

#define SYS_IOCTL 54

static int sys_ioctl(int fd, unsigned long request, void* arg) {
    int ret = __syscall3(SYS_IOCTL, fd, (int)request, (int)arg);
    if (ret < 0) {
        errno = -ret;
        return -1;
    }
    return ret;
}

int ioctl(int fd, unsigned long request, ...) {
    va_list ap;
    va_start(ap, request);
    void* arg = va_arg(ap, void*);
    va_end(ap);
    if (request == FIONBIO) {
        if (!arg) { errno = EFAULT; return -1; }
        int flags = fcntl(fd, F_GETFL);
        if (flags < 0) return -1;
        flags = *(const int*)arg ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
        return fcntl(fd, F_SETFL, flags) < 0 ? -1 : 0;
    }
    return sys_ioctl(fd, request, arg);
}

int tcgetattr(int fd, struct termios* t) {
    if (!t) { errno = EINVAL; return -1; }
    return sys_ioctl(fd, TCGETS, t) < 0 ? -1 : 0;
}

int tcsetattr(int fd, int optional_actions, const struct termios* t) {
    unsigned long request;
    if (!t) { errno = EINVAL; return -1; }
    switch (optional_actions) {
        case TCSANOW:   request = TCSETS; break;
        case TCSADRAIN: request = TCSETSW; break;
        case TCSAFLUSH: request = TCSETSF; break;
        default: errno = EINVAL; return -1;
    }
    return sys_ioctl(fd, request, (void*)t) < 0 ? -1 : 0;
}

int tcflush(int fd, int queue_selector) {
    return sys_ioctl(fd, TCFLSH, (void*)queue_selector) < 0 ? -1 : 0;
}

int tcdrain(int fd) {
    /* Console output is written synchronously; TCSBRK with a non-zero
     * argument is Linux's drain request. */
    return sys_ioctl(fd, TCSBRK, (void*)1) < 0 ? -1 : 0;
}

int tcflow(int fd, int action) {
    return sys_ioctl(fd, TCXONC, (void*)action) < 0 ? -1 : 0;
}

int tcsendbreak(int fd, int duration) {
    (void)duration;
    return sys_ioctl(fd, TCSBRK, (void*)0) < 0 ? -1 : 0;
}

pid_t tcgetsid(int fd) {
    struct termios t;
    if (tcgetattr(fd, &t) < 0) return -1;
    return getpid();
}

pid_t tcgetpgrp(int fd) {
    int pgrp = 0;
    if (sys_ioctl(fd, TIOCGPGRP, &pgrp) < 0) return -1;
    return (pid_t)pgrp;
}

int tcsetpgrp(int fd, pid_t pgrp) {
    int value = (int)pgrp;
    return sys_ioctl(fd, TIOCSPGRP, &value) < 0 ? -1 : 0;
}

void cfmakeraw(struct termios* t) {
    t->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    t->c_oflag &= ~(tcflag_t)OPOST;
    t->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    t->c_cflag |= CS8;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

speed_t cfgetospeed(const struct termios* t) {
    return t->c_cflag & CBAUD;
}

speed_t cfgetispeed(const struct termios* t) {
    return cfgetospeed(t);
}

int cfsetospeed(struct termios* t, speed_t speed) {
    if (speed & ~(speed_t)CBAUD) { errno = EINVAL; return -1; }
    t->c_cflag = (t->c_cflag & ~(tcflag_t)CBAUD) | speed;
    return 0;
}

int cfsetispeed(struct termios* t, speed_t speed) {
    /* One speed is shared by input and output; 0 means "same as output". */
    return speed == 0 ? 0 : cfsetospeed(t, speed);
}

int cfsetspeed(struct termios* t, speed_t speed) {
    return cfsetospeed(t, speed);
}
