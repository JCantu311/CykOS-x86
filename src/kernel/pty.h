#ifndef CYKOS_PTY_H
#define CYKOS_PTY_H

/* Pseudo-terminals: /dev/ptmx makes a pair; the master is held by a terminal
 * emulator, the slave (/dev/pts/N) is the terminal of the programs it runs.
 * The slave side has a Linux-style line discipline (termios): canonical line
 * editing, echo, CR/NL translation, VMIN/VTIME, and the interrupt keys.
 * Functions return a count, 0, or a negative errno; ptys are identified by
 * their number N. */

#define PTY_MAX 16

/* Allocates a pty; the caller holds one master reference. The slave stays
 * locked until TIOCSPTLCK clears it (unlockpt). */
int pty_create(int* id_out);
/* Opens the slave for process `pid` (one slave reference). With make_leader
 * (no O_NOCTTY) the first such opener becomes the session leader, which the
 * interrupt keys spare; TIOCSCTTY (login_tty) also makes one. */
int pty_open_slave(int id, unsigned int pid, int make_leader);
void pty_ref(int id, int master);
/* Drops a reference. When the last master reference goes, the terminal hangs
 * up: every process using the slave, except `closer`, is stopped (status
 * 129, as SIGHUP) and slave reads return end-of-file. */
void pty_unref(int id, int master, unsigned int closer);

int pty_read(int id, int master, void* buffer, unsigned int length, int nonblock);
int pty_write(int id, int master, const void* buffer, unsigned int length, int nonblock);
int pty_poll(int id, int master);
/* `arg` has been checked for pty_ioctl_size(request) bytes. */
int pty_ioctl(int id, int master, unsigned int request, void* arg, unsigned int caller);
unsigned int pty_ioctl_size(unsigned int request);

#endif
