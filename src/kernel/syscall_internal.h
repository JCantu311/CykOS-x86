#ifndef SYSCALL_INTERNAL_H
#define SYSCALL_INTERNAL_H

/* Definitions shared by the files that implement system calls: syscall.c
 * (dispatch, files, processes), syscall_net.c (sockets and poll/epoll)
 * and syscall_signal.c (signals). Not for other kernel code; use syscall.h there. */

#include "idt.h"
#include "eventpoll.h"
#include "vfs.h"
#include "unixsock.h"

/* Open-file slots shared by all processes, and the per-process descriptor
 * limit (descriptor numbers stay below libc's FD_SETSIZE of 64). */
#define MAX_FDS 512   /* descriptors of all processes, and those in flight on sockets */
#define FD_NUM_LIMIT 64
#define SYS_FILE_IO_LIMIT (1024 * 1024)
/* Pipe capacity. Programs written for Linux assume 64 KiB (e.g. Links writes
 * its start-up data into a pipe it only reads later); POSIX only requires 512. */
#define PIPE_BUF_SIZE 65536



typedef struct {
    char data[PIPE_BUF_SIZE];
    unsigned int head;
    unsigned int tail;
    unsigned int count;
    int readers;
    int writers;
} pipe_buf_t;

#define OPEN_ACCMODE 0x0003
#define OPEN_RDONLY  0x0000
#define OPEN_WRONLY  0x0001
#define OPEN_RDWR    0x0002
#define OPEN_CREAT   0x0040
#define OPEN_EXCL    0x0080
#define OPEN_NOCTTY  0x0100
#define OPEN_TRUNC   0x0200
#define OPEN_APPEND  0x0400
#define OPEN_NONBLOCK 0x0800
#define OPEN_LARGEFILE 0x8000
#define OPEN_NOFOLLOW  0x20000  /* there are no symbolic links */
#define OPEN_CLOEXEC   0x80000  /* sets FD_CLOEXEC on the new descriptor */
#define OPEN_SUPPORTED (OPEN_ACCMODE | OPEN_CREAT | OPEN_EXCL | OPEN_NOCTTY | OPEN_TRUNC | \
                        OPEN_APPEND | OPEN_NONBLOCK | OPEN_LARGEFILE | OPEN_NOFOLLOW | OPEN_CLOEXEC)

/* An open file description: shared by the descriptors that dup,
 * fcntl(F_DUPFD), fork and SCM_RIGHTS copy from one open(), pipe(), socket()
 * and so on, as POSIX requires (kmalloc'd, reference-counted;
 * syscall_fd_offset_create in syscall.c). It holds the file offset of a
 * regular file or shared memory object (`positioned`); fcntl(F_SETFL) sets
 * the status flags of every descriptor that shares it. Its address also
 * names the description as the owner of flock() locks. */
typedef struct {
    unsigned int refs;
    unsigned int value;       /* the offset, when `positioned` */
    unsigned int positioned;
} fd_offset_t;

typedef struct {
    int in_use;
    int fd_num;
    vfs_file_t entry;
    unsigned int cursor;   /* the offset when `offset` holds none; /dev/input: grab generation */
    fd_offset_t* offset;   /* the open file description shared with copies, or null */
    unsigned int flags;
    unsigned int owner;
    char path[VFS_PATH_MAX];
    pipe_buf_t* pipe;
    int pipe_write;
    int sock;          /* socket id + 1; 0 when the descriptor is not a socket */
    int written;       /* regular file written through this descriptor */
    int device;        /* FD_DEVICE_*, else 0; for /dev/input `cursor` holds the grab generation */
    int shm;           /* shared memory object id + 1 (shm.c); 0 otherwise */
    int unix_sock;     /* AF_UNIX socket id + 1 (unixsock.c); 0 otherwise */
    int pty;           /* pseudo-terminal number + 1 (pty.c); 0 otherwise */
    int pty_master;    /* with `pty`: the master side (/dev/ptmx), else the slave */
    int cloexec;       /* FD_CLOEXEC: closed when this process calls execve */
    eventfd_t* evfd;   /* eventfd counter (eventpoll.c), else null */
    epoll_t* epoll;    /* epoll interest list (eventpoll.c), else null */
} fd_table_t;

#define FD_DEVICE_NULL 1   /* /dev/null: reads end of file, writes vanish */
#define FD_DEVICE_ZERO 2   /* /dev/zero: reads zeroes, writes vanish */
#define FD_DEVICE_INPUT 3  /* /dev/input: keyboard and mouse events (input.c) */
#define FD_DEVICE_RANDOM 4 /* /dev/random, /dev/urandom: random.c's generator */
#define FD_DEVICE_CONSOLE 5 /* a copy (dup) of the implicit console stdin, stdout or
                               stderr, which have no slot: `cursor` is the stream (0-2) */

#define INFLIGHT_OWNER 0xFFFFFFFEu   /* descriptors in flight on an AF_UNIX socket */

/* eventfd and epoll flags (Linux values) */
#define EVFD_SEMAPHORE 1u
#define EVFD_NONBLOCK  0x800u
#define EVFD_CLOEXEC   0x80000u
#define EPOLL_OP_DEL   2

extern fd_table_t* g_fds;

/* The file offset of descriptor `f` (shared with its copies when possible). */
static inline unsigned int fd_pos(const fd_table_t* f) {
    return f->offset && f->offset->positioned ? f->offset->value : f->cursor;
}
static inline void fd_set_pos(fd_table_t* f, unsigned int value) {
    if (f->offset && f->offset->positioned) f->offset->value = value;
    else f->cursor = value;
}

/* syscall.c */
int syscall_find_fd_slot(unsigned int owner, int fd_num);
/* A console copy (FD_DEVICE_CONSOLE) acts as the console stream it copied:
 * sets *fd to that stream and *slot to -1, which the console paths expect. */
void syscall_console_alias(int* fd, int* slot);
void syscall_fd_share(int slot);
int syscall_alloc_fd_slot(void);
int syscall_alloc_fd_num(unsigned int owner);
void syscall_close_fd_slot(int slot);
void syscall_fd_add_ref(int slot);
int syscall_user_range_valid(const registers_t* regs, unsigned int address, unsigned int length);
int syscall_user_range_writable(const registers_t* regs, unsigned int address, unsigned int length);
int syscall_user_string_valid(const registers_t* regs, const char* string, unsigned int maximum);
int syscall_absolute_path(const char* path, char output[VFS_PATH_MAX]);
int syscall_stdin_poll(void);

void syscall_exit_current_task(int exit_code) __attribute__((noreturn));
void syscall_print_hex(unsigned int value);

/* The signal ABI shared with libc (<signal.h>, <sys/ucontext.h>). */
typedef struct {
    int signo;
    int error;
    int code;
    int pid;
    unsigned int uid;
    unsigned int address;
    int status;
    unsigned int value;
} syscall_siginfo_t;

typedef struct {
    unsigned int gregs[19];
    unsigned int fpregs;
    unsigned int oldmask;
    unsigned int cr2;
} syscall_mcontext_t;

typedef struct {
    unsigned int flags;
    unsigned int link;
    struct {
        unsigned int sp;
        int flags;
        unsigned int size;
    } stack;
    syscall_mcontext_t mcontext;
    unsigned int sigmask;
    unsigned char fpstate[112];
} syscall_ucontext_t;

typedef struct {
    unsigned int restorer;
    int signal;
    unsigned int info_address;
    unsigned int context_address;
    syscall_siginfo_t info;
    syscall_ucontext_t context;
} syscall_signal_frame_t;

typedef struct {
    unsigned int handler;
    unsigned int mask;
    int flags;
    unsigned int restorer;
} syscall_sigaction_t;

_Static_assert(sizeof(syscall_siginfo_t) == 32, "siginfo ABI size");
_Static_assert(sizeof(syscall_ucontext_t) == 224, "ucontext ABI size");
_Static_assert(sizeof(syscall_sigaction_t) == 16, "sigaction ABI size");

/* syscall_signal.c */
void syscall_signal_call(registers_t* regs, unsigned int num,
                         unsigned int arg1, unsigned int arg2, unsigned int arg3);

/* syscall_memory.c */
void syscall_memory_call(registers_t* regs, unsigned int num,
                         unsigned int arg1, unsigned int arg2, unsigned int arg3);

/* syscall_process.c */
void syscall_process_call(registers_t* regs, unsigned int num,
                          unsigned int arg1, unsigned int arg2, unsigned int arg3);

/* syscall.c: descriptors and working directories that follow a process */
void syscall_copy_cwd(unsigned int parent, unsigned int child);
void syscall_close_cloexec_fds(unsigned int pid);
void syscall_clone_process_fds(unsigned int parent_pid, unsigned int child_pid);

/* syscall_display.c */
void syscall_display_call(registers_t* regs, unsigned int num,
                          unsigned int arg1, unsigned int arg2, unsigned int arg3);
int syscall_graphics_mode_active(void);
void syscall_display_process_exited(unsigned int pid);
void syscall_display_exec(unsigned int pid);
extern int g_framebuffer_handed_out; /* syscall.c */

/* syscall_sound.c */
void syscall_sound_call(registers_t* regs, unsigned int num,
                        unsigned int arg1, unsigned int arg2, unsigned int arg3);

/* syscall_net.c */
void syscall_socket_call(registers_t* regs, unsigned int num,
                         unsigned int arg1, unsigned int arg2, unsigned int arg3);
int syscall_fd_poll(int fd);
int syscall_unix_unlink(const char* absolute_path);
int syscall_unix_bound(const char* absolute_path);
int syscall_unix_recv(int id, const unix_iov_t* iov, int iovcnt, int flags, int nonblock,
                      int* fds, int fds_room, unix_addr_t* from, int* msg_flags);

#endif
