/* Pseudo-terminals: /dev/ptmx and /dev/pts/N (see <pty.h>, <stdlib.h>). */
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int posix_openpt(int flags) {
    return open("/dev/ptmx", flags & (O_RDWR | O_NOCTTY | O_NONBLOCK));
}

int grantpt(int fd) {
    unsigned int n;
    return ioctl(fd, TIOCGPTN, &n) == 0 ? 0 : -1;
}

int unlockpt(int fd) {
    int unlock = 0;
    return ioctl(fd, TIOCSPTLCK, &unlock);
}

int ptsname_r(int fd, char* buf, size_t buflen) {
    unsigned int n;
    if (ioctl(fd, TIOCGPTN, &n) != 0) return errno;
    if (!buf || (size_t)snprintf(buf, buflen, "/dev/pts/%u", n) >= buflen) {
        errno = ERANGE;
        return ERANGE;
    }
    return 0;
}

char* ptsname(int fd) {
    static char name[24];
    return ptsname_r(fd, name, sizeof(name)) == 0 ? name : (char*)0;
}

int openpty(int* amaster, int* aslave, char* name, const struct termios* termp,
            const struct winsize* winp) {
    char slave_name[24];
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) return -1;
    if (grantpt(master) != 0 || unlockpt(master) != 0 ||
        ptsname_r(master, slave_name, sizeof(slave_name)) != 0) {
        close(master);
        return -1;
    }
    int slave = open(slave_name, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        close(master);
        return -1;
    }
    if (termp) tcsetattr(slave, TCSANOW, termp);
    if (winp) ioctl(slave, TIOCSWINSZ, winp);
    if (name) strcpy(name, slave_name);
    *amaster = master;
    *aslave = slave;
    return 0;
}

int login_tty(int fd) {
    setsid();
    if (ioctl(fd, TIOCSCTTY, 0) != 0) return -1;
    for (int std = 0; std <= 2; std++) {
        if (dup2(fd, std) < 0) return -1;
    }
    if (fd > 2) close(fd);
    return 0;
}

pid_t forkpty(int* amaster, char* name, const struct termios* termp, const struct winsize* winp) {
    int master, slave;
    if (openpty(&master, &slave, name, termp, winp) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(master);
        close(slave);
        return -1;
    }
    if (pid == 0) {
        close(master);
        if (login_tty(slave) != 0) _exit(1);
        return 0;
    }
    close(slave);
    *amaster = master;
    return pid;
}
