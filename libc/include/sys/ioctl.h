#ifndef _SYS_IOCTL_H
#define _SYS_IOCTL_H

/* ioctl() with the Linux i386 request numbers. Terminal requests work on the
 * console descriptors 0-2 and on pseudo-terminals (<pty.h>). */

#ifndef _IOC
#define _IOC_NRBITS  8
#define _IOC_TYPEBITS 8
#define _IOC_SIZEBITS 14
#define _IOC_DIRBITS 2
#define _IOC_NONE  0U
#define _IOC_WRITE 1U
#define _IOC_READ  2U
#define _IOC(dir, type, nr, size) \
    (((unsigned int)(dir) << 30) | ((unsigned int)(size) << 16) | \
     ((unsigned int)(type) << 8) | (unsigned int)(nr))
#define _IO(type, nr)       _IOC(_IOC_NONE, type, nr, 0)
#define _IOR(type, nr, size)  _IOC(_IOC_READ, type, nr, sizeof(size))
#define _IOW(type, nr, size)  _IOC(_IOC_WRITE, type, nr, sizeof(size))
#define _IOWR(type, nr, size) _IOC(_IOC_READ | _IOC_WRITE, type, nr, sizeof(size))
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TCSBRK      0x5409
#define TCXONC      0x540A
#define TCFLSH      0x540B
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define FIONREAD    0x541B
#define TIOCINQ     FIONREAD
#define FIONBIO     0x5421 /* emulated with fcntl(F_SETFL, O_NONBLOCK) */
#define TIOCSCTTY   0x540E /* make a pty slave the caller's terminal (session leader) */
#define TIOCNOTTY   0x5422
#define TIOCGPTN    0x80045430 /* pty master: the number N of /dev/pts/N */
#define TIOCSPTLCK  0x40045431 /* pty master: lock (1) or unlock (0) the slave */
/* CykOS: the number of interrupt keys (Ctrl+C, Ctrl+\) typed at this terminal
 * since the last call, then reset. The keys stop every program on the terminal
 * but its session leader, which can poll this to notice them. Only the
 * session leader may use it (EACCES otherwise). */
#define TIOCCYKINTR 0x80045470

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif

#endif
