#ifndef TERMINAL_H
#define TERMINAL_H

/*
 * Console terminal interface.
 *
 * The kernel does not implement a terminal itself. The shell registers a
 * terminal (src/user/terminal.rs) and the kernel routes the console side of
 * user programs through it: reads from stdin, writes to stdout/stderr, poll
 * readiness, and terminal ioctls. Without a registered terminal the kernel
 * falls back to its plain console.
 *
 * Linux-compatible ioctl requests are used, so a future libc termios layer
 * maps directly onto them.
 */

#define TERM_TCGETS     0x5401u
#define TERM_TCSETS     0x5402u
#define TERM_TCSETSW    0x5403u
#define TERM_TCSETSF    0x5404u
#define TERM_TCSBRK     0x5409u
#define TERM_TCXONC     0x540Au
#define TERM_TCFLSH     0x540Bu
#define TERM_TIOCGPGRP  0x540Fu
#define TERM_TIOCSPGRP  0x5410u
#define TERM_TIOCGWINSZ 0x5413u
#define TERM_TIOCSWINSZ 0x5414u
#define TERM_FIONREAD   0x541Bu

#define TERM_TERMIOS_SIZE 36u /* Linux i386 struct termios (kernel layout) */
#define TERM_WINSIZE_SIZE 8u

/* read() result asking the kernel to interrupt the foreground program
 * (the terminal saw the VINTR/VQUIT character with ISIG enabled). */
#define TERM_READ_INTERRUPT (-4)

typedef struct {
    /* Writes program output. is_error is set for stderr. Returns bytes. */
    int (*write)(const char* data, unsigned int length, int is_error);
    /* Reads input. Returns bytes (0 = end of file), -11 (EAGAIN) when
     * nonblock is set and nothing is ready, or TERM_READ_INTERRUPT. Called
     * with interrupts enabled; may sleep. */
    int (*read)(char* buffer, unsigned int length, int nonblock);
    /* 1 when read() would return without blocking. */
    int (*poll_in)(void);
    /* Terminal ioctl; arg has been validated for the request's size.
     * Returns a non-negative result or -errno. */
    int (*ioctl)(unsigned int request, void* arg);
    /* Called before and after each program: restore cooked mode, default
     * attributes and a visible cursor; drop unread input. */
    void (*program_reset)(void);
} cyk_terminal_ops_t;

void terminal_register(const cyk_terminal_ops_t* ops);
const cyk_terminal_ops_t* terminal_get(void);
void syscall_terminal_program_reset(void);
void syscall_sound_program_reset(void);

#endif
