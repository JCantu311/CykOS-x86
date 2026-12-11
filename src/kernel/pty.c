/* Pseudo-terminals (see pty.h).
 *
 * Bytes written to the master go through input processing (ICRNL, the
 * interrupt keys, and in canonical mode line editing with echo) into the
 * input queue the slave reads. Bytes written to the slave go through output
 * processing (ONLCR) into the output queue the master reads; echo goes there
 * too. In canonical mode the input queue holds whole lines, and `records`
 * holds their lengths (0 marks an end-of-file from VEOF on an empty line).
 *
 * The interrupt keys and hang-ups do not send signals: they stop processes
 * through syscall_pty_stop_users with the exit status the signal would give.
 *
 * Runs in system calls (not preempted); blocking calls sleep in 1 ms steps
 * and give up with -EINTR when the caller is being stopped. Buffers are
 * kernel-owned (kmalloc): a pty outlives the process that made it. */
#include "pty.h"
#include "heap.h"
#include "cykastd.h"
#include "idt.h"
#include "sched.h"
#include "usercmd.h"
#include "permissions.h"
#include "syscall.h"
#include "terminal.h"

#define PTY_IN_SIZE   4096u     /* processed input waiting for the slave */
#define PTY_OUT_SIZE  16384u    /* output waiting for the master */
#define PTY_LINE_MAX  1024u     /* a canonical line being edited */
#define PTY_RECORDS   128u

/* Linux i386 struct termios (kernel layout, 36 bytes). */
#define T_IFLAG 0
#define T_OFLAG 4
#define T_CFLAG 8
#define T_LFLAG 12
#define T_CC    17
#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define VSUSP 10
#define VEOL 11
#define VWERASE 14
#define VEOL2 16
#define ISTRIP 0x0020u
#define INLCR  0x0040u
#define IGNCR  0x0080u
#define ICRNL  0x0100u
#define OPOST  0x0001u
#define ONLCR  0x0004u
#define OCRNL  0x0008u
#define ISIG   0x0001u
#define ICANON 0x0002u
#define ECHO   0x0008u
#define ECHOE  0x0010u
#define ECHOK  0x0020u
#define ECHONL 0x0040u
#define ECHOCTL 0x0200u
#define IEXTEN 0x8000u

#define TIOCSCTTY  0x540Eu
#define TIOCNOTTY  0x5422u
#define TIOCGPTN   0x80045430u
#define TIOCSPTLCK 0x40045431u
#define TIOCCYKINTR 0x80045470u  /* CykOS: read and clear the interrupt count */

#define POLL_IN  0x01
#define POLL_OUT 0x04
#define POLL_ERR 0x08
#define POLL_HUP 0x10

typedef struct {
    int in_use;
    unsigned int master_refs, slave_refs;
    int slave_opened;           /* the slave has been opened at least once */
    int locked;                 /* the slave cannot be opened yet */
    int hung_up;                /* the master is gone */
    unsigned int leader;        /* session leader: spared by the interrupt keys */
    unsigned int interrupts;    /* interrupt keys typed since TIOCCYKINTR last read them */
    unsigned int owner_uid;
    unsigned char termios[36];
    unsigned short winsize[4];
    unsigned char* in;          /* PTY_IN_SIZE, then PTY_OUT_SIZE, then PTY_LINE_MAX */
    unsigned char* out;
    unsigned char* line;
    unsigned int in_head, in_count;
    unsigned int out_head, out_count;
    unsigned int line_len;
    unsigned int records[PTY_RECORDS];
    unsigned int rec_head, rec_count;
} pty_t;

static pty_t* g_ptys;

static unsigned int t_get(const pty_t* p, unsigned int offset) {
    unsigned int v;
    memcpy(&v, p->termios + offset, 4);
    return v;
}

static pty_t* pty_get(int id) {
    if (!g_ptys || id < 0 || id >= PTY_MAX || !g_ptys[id].in_use) return (pty_t*)0;
    return &g_ptys[id];
}

static int pty_canonical(const pty_t* p) { return (t_get(p, T_LFLAG) & ICANON) != 0; }

static void pty_default_termios(pty_t* p) {
    static const unsigned char cc[19] = {
        3, 0x1C, 0x7F, 0x15, 4, 0, 1, 0, 0x11, 0x13, 0x1A, 0, 0x12, 0x0F, 0x17, 0x16, 0, 0, 0
    };
    unsigned int iflag = ICRNL | 0x0400u /* IXON */, oflag = OPOST | ONLCR;
    unsigned int cflag = 0x00BFu;   /* B38400 | CS8 | CREAD */
    unsigned int lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | 0x0800u /* ECHOKE */ | IEXTEN;
    memset(p->termios, 0, sizeof(p->termios));
    memcpy(p->termios + T_IFLAG, &iflag, 4);
    memcpy(p->termios + T_OFLAG, &oflag, 4);
    memcpy(p->termios + T_CFLAG, &cflag, 4);
    memcpy(p->termios + T_LFLAG, &lflag, 4);
    memcpy(p->termios + T_CC, cc, sizeof(cc));
}

static void pty_wait(void) {
    __asm__ volatile("sti" ::: "memory");
    sched_sleep_ms(1u);
    __asm__ volatile("cli" ::: "memory");
}

static int pty_cannot_wait(int nonblock) {
    if (nonblock) return -EAGAIN;
    if (usercmd_wait_interrupted()) return -EINTR;
    return 0;
}

/* ---- queues ---- */

static void ring_put(unsigned char* ring, unsigned int size, unsigned int head, unsigned int* count,
                     unsigned char c) {
    ring[(head + *count) % size] = c;
    (*count)++;
}

static unsigned int ring_take(const unsigned char* ring, unsigned int size, unsigned int* head,
                              unsigned int* count, unsigned char* out, unsigned int n) {
    if (n > *count) n = *count;
    for (unsigned int i = 0; i < n; i++) out[i] = ring[(*head + i) % size];
    *head = (*head + n) % size;
    *count -= n;
    return n;
}

/* Output toward the master, with output processing. Returns 0 when there
 * is no room for the (possibly expanded) byte. */
static int pty_output_byte(pty_t* p, unsigned char c) {
    unsigned int oflag = t_get(p, T_OFLAG);
    if (oflag & OPOST) {
        if (c == '\n' && (oflag & ONLCR)) {
            if (PTY_OUT_SIZE - p->out_count < 2u) return 0;
            ring_put(p->out, PTY_OUT_SIZE, p->out_head, &p->out_count, '\r');
        } else if (c == '\r' && (oflag & OCRNL)) {
            c = '\n';
        }
    }
    if (p->out_count >= PTY_OUT_SIZE) return 0;
    ring_put(p->out, PTY_OUT_SIZE, p->out_head, &p->out_count, c);
    return 1;
}

static void pty_echo(pty_t* p, const char* text) {
    while (*text) (void)pty_output_byte(p, (unsigned char)*text++);   /* echo is dropped when full */
}

/* Echoes a typed character: control characters as ^X with ECHOCTL. */
static void pty_echo_char(pty_t* p, unsigned char c) {
    unsigned int lflag = t_get(p, T_LFLAG);
    if (!(lflag & ECHO)) {
        if (c == '\n' && (lflag & ECHONL) && (lflag & ICANON)) (void)pty_output_byte(p, c);
        return;
    }
    if (c < 0x20 && c != '\n' && c != '\t' && c != '\r' && (lflag & ECHOCTL)) {
        char text[3] = { '^', (char)(c + 0x40), 0 };
        pty_echo(p, text);
    } else if (c == 0x7F && (lflag & ECHOCTL)) {
        pty_echo(p, "^?");
    } else {
        (void)pty_output_byte(p, c);
    }
}

/* Removes the last character of the line being edited (a whole UTF-8
 * sequence) and erases it on screen. */
static void pty_erase_one(pty_t* p) {
    if (!p->line_len) return;
    unsigned char last;
    do {
        last = p->line[--p->line_len];
    } while (p->line_len && (last & 0xC0u) == 0x80u);
    unsigned int lflag = t_get(p, T_LFLAG);
    if ((lflag & ECHO) && (lflag & ECHOE)) {
        pty_echo(p, "\b \b");
        if ((last < 0x20 || last == 0x7F) && last != '\t' && (lflag & ECHOCTL)) pty_echo(p, "\b \b");
    }
}

/* Moves the edited line into the input queue as one record. */
static void pty_finish_line(pty_t* p) {
    for (unsigned int i = 0; i < p->line_len; i++)
        ring_put(p->in, PTY_IN_SIZE, p->in_head, &p->in_count, p->line[i]);
    p->records[(p->rec_head + p->rec_count) % PTY_RECORDS] = p->line_len;
    p->rec_count++;
    p->line_len = 0;
}

static void pty_flush_input(pty_t* p) {
    p->in_head = p->in_count = 0;
    p->rec_head = p->rec_count = 0;
    p->line_len = 0;
}

/* Room for one more typed byte without losing anything. */
static int pty_input_room(const pty_t* p) {
    if (pty_canonical(p))
        return p->in_count + p->line_len + 1u <= PTY_IN_SIZE && p->rec_count < PTY_RECORDS;
    return p->in_count < PTY_IN_SIZE;
}

/* One byte typed at the terminal. Returns the exit status of the signal it
 * raised (130 interrupt, 131 quit), else 0. */
static int pty_input_byte(pty_t* p, unsigned char c) {
    unsigned int iflag = t_get(p, T_IFLAG), lflag = t_get(p, T_LFLAG);
    const unsigned char* cc = p->termios + T_CC;
    if (iflag & ISTRIP) c &= 0x7Fu;
    if (c == '\r') {
        if (iflag & IGNCR) return 0;
        if (iflag & ICRNL) c = '\n';
    } else if (c == '\n' && (iflag & INLCR)) {
        c = '\r';
    }
    if (lflag & ISIG) {
        if (c && (c == cc[VINTR] || c == cc[VQUIT])) {
            pty_flush_input(p);
            pty_echo_char(p, c);
            return c == cc[VINTR] ? 128 + 2 : 128 + 3;
        }
        if (c && c == cc[VSUSP]) return 0;   /* no job control: ignored */
    }
    if (!(lflag & ICANON)) {
        ring_put(p->in, PTY_IN_SIZE, p->in_head, &p->in_count, c);
        pty_echo_char(p, c);
        return 0;
    }
    if (c && c == cc[VERASE]) {
        pty_erase_one(p);
        return 0;
    }
    if (c && c == cc[VKILL]) {
        while (p->line_len) pty_erase_one(p);
        return 0;
    }
    if (c && c == cc[VWERASE] && (lflag & IEXTEN)) {
        while (p->line_len && (p->line[p->line_len - 1] == ' ' || p->line[p->line_len - 1] == '\t'))
            pty_erase_one(p);
        while (p->line_len && p->line[p->line_len - 1] != ' ' && p->line[p->line_len - 1] != '\t')
            pty_erase_one(p);
        return 0;
    }
    if (c && c == cc[VEOF]) {
        pty_finish_line(p);   /* an empty line is end of file */
        return 0;
    }
    int ends_line = c == '\n' || (c && (c == cc[VEOL] || c == cc[VEOL2]));
    if (!ends_line && p->line_len >= PTY_LINE_MAX - 1u) return 0;   /* the line is full */
    p->line[p->line_len++] = c;
    pty_echo_char(p, c);
    if (ends_line) pty_finish_line(p);
    return 0;
}

/* ---- lifetime ---- */

int pty_create(int* id_out) {
    if (!g_ptys) {
        g_ptys = (pty_t*)kcalloc(PTY_MAX, sizeof(pty_t));
        if (!g_ptys) return -ENOMEM;
    }
    for (int i = 0; i < PTY_MAX; i++) {
        pty_t* p = &g_ptys[i];
        if (p->in_use) continue;
        unsigned char* buffers = (unsigned char*)kmalloc(PTY_IN_SIZE + PTY_OUT_SIZE + PTY_LINE_MAX);
        if (!buffers) return -ENOMEM;
        memset(p, 0, sizeof(*p));
        p->in_use = 1;
        p->in = buffers;
        p->out = buffers + PTY_IN_SIZE;
        p->line = buffers + PTY_IN_SIZE + PTY_OUT_SIZE;
        p->master_refs = 1;
        p->locked = 1;
        p->owner_uid = permissions_uid();
        p->winsize[0] = 24;
        p->winsize[1] = 80;
        pty_default_termios(p);
        *id_out = i;
        return 0;
    }
    return -ENOSPC;
}

int pty_open_slave(int id, unsigned int pid, int make_leader) {
    pty_t* p = pty_get(id);
    if (!p || p->hung_up) return -EIO;
    if (p->locked) return -EIO;
    unsigned int uid = permissions_uid();
    if (uid != 0 && uid != p->owner_uid) return -EACCES;
    p->slave_refs++;
    if (make_leader && !p->leader) p->leader = pid;
    p->slave_opened = 1;
    return 0;
}

void pty_ref(int id, int master) {
    pty_t* p = pty_get(id);
    if (!p) return;
    if (master) p->master_refs++;
    else p->slave_refs++;
}

void pty_unref(int id, int master, unsigned int closer) {
    pty_t* p = pty_get(id);
    if (!p) return;
    if (master) {
        if (p->master_refs && --p->master_refs == 0) {
            p->hung_up = 1;
            syscall_pty_stop_users(id, closer, 0, 128 + 1);   /* hang-up */
        }
    } else if (p->slave_refs) {
        p->slave_refs--;
    }
    if (!p->master_refs && !p->slave_refs) {
        free(p->in);
        memset(p, 0, sizeof(*p));
    }
}

/* ---- data ---- */

int pty_read(int id, int master, void* buffer, unsigned int length, int nonblock) {
    unsigned char* out = (unsigned char*)buffer;
    if (!length) return 0;
    unsigned int start = idt_get_millis();   /* VTIME: since the read began or the last byte arrived */
    unsigned int seen = 0;
    for (;;) {
        pty_t* p = pty_get(id);
        if (!p) return -EBADF;
        if (master) {
            if (p->out_count)
                return (int)ring_take(p->out, PTY_OUT_SIZE, &p->out_head, &p->out_count, out, length);
            if (p->slave_opened && !p->slave_refs) return -EIO;   /* every slave closed */
        } else if (pty_canonical(p)) {
            if (p->rec_count) {
                unsigned int* record = &p->records[p->rec_head];
                unsigned int n = *record < length ? *record : length;
                ring_take(p->in, PTY_IN_SIZE, &p->in_head, &p->in_count, out, n);
                *record -= n;
                if (!*record) {
                    p->rec_head = (p->rec_head + 1u) % PTY_RECORDS;
                    p->rec_count--;
                }
                return (int)n;
            }
            if (p->hung_up) return 0;
        } else {
            const unsigned char* cc = p->termios + T_CC;
            unsigned int vmin = cc[VMIN], vtime = cc[VTIME] * 100u;
            unsigned int want = vmin < length ? vmin : length;
            if (p->in_count > seen) {   /* a byte arrived: restart the inter-byte timer */
                seen = p->in_count;
                if (vmin) start = idt_get_millis();
            }
            unsigned int waited = idt_get_millis() - start;
            if (p->in_count && (p->in_count >= want || !vmin || (vtime && waited >= vtime) || p->hung_up))
                return (int)ring_take(p->in, PTY_IN_SIZE, &p->in_head, &p->in_count, out, length);
            if (p->hung_up) return 0;
            if (!vmin && (!vtime || waited >= vtime)) return 0;   /* polling read, or timed out */
        }
        int r = pty_cannot_wait(nonblock);
        if (r) return r;
        pty_wait();
    }
}

int pty_write(int id, int master, const void* buffer, unsigned int length, int nonblock) {
    const unsigned char* in = (const unsigned char*)buffer;
    unsigned int done = 0;
    while (done < length) {
        pty_t* p = pty_get(id);
        if (!p) return -EBADF;
        if (master) {
            int signal = 0;
            while (done < length && pty_input_room(p)) {
                signal = pty_input_byte(p, in[done++]);
                if (signal) break;
            }
            if (signal) {
                p->interrupts++;
                syscall_pty_stop_users(id, p->leader, 0, signal);
            }
        } else {
            if (p->hung_up) return done ? (int)done : -EIO;
            while (done < length && pty_output_byte(p, in[done])) done++;
        }
        if (done == length) break;
        int r = pty_cannot_wait(nonblock);
        if (r) return done ? (int)done : r;
        pty_wait();
    }
    return (int)done;
}

int pty_poll(int id, int master) {
    pty_t* p = pty_get(id);
    if (!p) return POLL_ERR;
    int ev = 0;
    if (master) {
        if (p->out_count) ev |= POLL_IN;
        if (pty_input_room(p)) ev |= POLL_OUT;
        if (p->slave_opened && !p->slave_refs) ev |= POLL_HUP;
        return ev;
    }
    if (p->hung_up) return POLL_IN | POLL_HUP;
    if (pty_canonical(p) ? p->rec_count != 0 : p->in_count != 0) ev |= POLL_IN;
    if (PTY_OUT_SIZE - p->out_count >= 2u) ev |= POLL_OUT;
    return ev;
}

/* ---- control ---- */

unsigned int pty_ioctl_size(unsigned int request) {
    switch (request) {
        case TERM_TCGETS: case TERM_TCSETS: case TERM_TCSETSW: case TERM_TCSETSF:
            return TERM_TERMIOS_SIZE;
        case TERM_TIOCGWINSZ: case TERM_TIOCSWINSZ:
            return TERM_WINSIZE_SIZE;
        case TERM_FIONREAD: case TERM_TIOCGPGRP: case TERM_TIOCSPGRP: case TIOCGPTN: case TIOCSPTLCK:
        case TIOCCYKINTR:
            return 4u;
        default:
            return 0u;   /* value argument, or none */
    }
}

int pty_ioctl(int id, int master, unsigned int request, void* arg, unsigned int caller) {
    pty_t* p = pty_get(id);
    if (!p) return -EBADF;
    switch (request) {
        case TERM_TCGETS:
            memcpy(arg, p->termios, sizeof(p->termios));
            return 0;
        case TERM_TCSETS: case TERM_TCSETSW: case TERM_TCSETSF: {
            int was_canonical = pty_canonical(p);
            memcpy(p->termios, arg, sizeof(p->termios));
            if (request == TERM_TCSETSF) pty_flush_input(p);
            int canonical = pty_canonical(p);
            if (was_canonical && !canonical) {
                /* The line being edited becomes readable input. */
                for (unsigned int i = 0; i < p->line_len && p->in_count < PTY_IN_SIZE; i++)
                    ring_put(p->in, PTY_IN_SIZE, p->in_head, &p->in_count, p->line[i]);
                p->line_len = 0;
                p->rec_head = p->rec_count = 0;
            } else if (!was_canonical && canonical) {
                p->rec_head = 0;
                p->rec_count = p->in_count ? 1u : 0u;
                p->records[0] = p->in_count;
            }
            return 0;
        }
        case TERM_TIOCGWINSZ:
            memcpy(arg, p->winsize, sizeof(p->winsize));
            return 0;
        case TERM_TIOCSWINSZ:
            memcpy(p->winsize, arg, sizeof(p->winsize));
            return 0;
        case TERM_FIONREAD:
            *(unsigned int*)arg = master ? p->out_count
                                : pty_canonical(p) ? (p->rec_count ? p->records[p->rec_head] : 0u) : p->in_count;
            return 0;
        case TERM_TCFLSH: {
            unsigned int which = (unsigned int)arg;
            if (which == 0 || which == 2) pty_flush_input(p);
            if (which == 1 || which == 2) p->out_head = p->out_count = 0;
            return which <= 2 ? 0 : -EINVAL;
        }
        case TERM_TIOCGPGRP:
            *(unsigned int*)arg = p->leader ? p->leader : caller;
            return 0;
        case TERM_TIOCSPGRP:
        case TIOCNOTTY:
        case TERM_TCSBRK:
        case TERM_TCXONC:
            return 0;
        case TIOCSCTTY:
            if (master) return -EINVAL;
            p->leader = caller;
            return 0;
        case TIOCGPTN:
            if (!master) return -ENOTTY;
            *(unsigned int*)arg = (unsigned int)id;
            return 0;
        case TIOCSPTLCK:
            if (!master) return -ENOTTY;
            p->locked = *(const int*)arg != 0;
            return 0;
        case TIOCCYKINTR:
            /* The session leader is spared by the interrupt keys (there is no
             * signal delivery); it polls this count to stop what it is doing,
             * as a shell running a loop does. Only the leader may read (and so
             * clear) it: another program could otherwise hide a ^C from it. */
            if (master || !p->leader || caller != p->leader) return -EACCES;   /* -EPERM is -1: libc reads it as EIO */
            *(unsigned int*)arg = p->interrupts;
            p->interrupts = 0;
            return 0;
        default:
            return -ENOTTY;
    }
}
