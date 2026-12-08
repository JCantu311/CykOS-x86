#include "syscall.h"
#include "idt.h"
#include "cykastd.h"
#include "vfs.h"
#include "heap.h"
#include "modload.h"
#include "usercmd.h"
#include "permissions.h"
#include "paging.h"
#include "usb.h"
#include "sched.h"
#include "gdt.h"
#include "net.h"
#include "terminal.h"
#include "rtc.h"
#include "random.h"
#include "input.h"
#include "shm.h"
#include "unixsock.h"
#include "pty.h"
#include <stddef.h>

/* Open-file slots shared by all processes, and the per-process descriptor
 * limit (descriptor numbers stay below libc's FD_SETSIZE of 64). */
#define MAX_FDS 512   /* descriptors of all processes, and those in flight on sockets */
#define FD_NUM_LIMIT 64
#define SYS_FILE_IO_LIMIT (1024 * 1024)
/* Pipe capacity. Programs written for Linux assume 64 KiB (e.g. Links writes
 * its start-up data into a pipe it only reads later); POSIX only requires 512. */
#define PIPE_BUF_SIZE 65536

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

typedef struct {
    int in_use;
    int fd_num;
    vfs_file_t entry;
    unsigned int cursor;
    unsigned int flags;
    unsigned int owner;
    char path[128];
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
} fd_table_t;

#define FD_DEVICE_NULL 1   /* /dev/null: reads end of file, writes vanish */
#define FD_DEVICE_ZERO 2   /* /dev/zero: reads zeroes, writes vanish */
#define FD_DEVICE_INPUT 3  /* /dev/input: keyboard and mouse events (input.c) */
#define FD_DEVICE_RANDOM 4 /* /dev/random, /dev/urandom: random.c's generator */

#define INFLIGHT_OWNER 0xFFFFFFFEu   /* descriptors in flight on an AF_UNIX socket */

/* "/DEV/PTMX" -> -2, "/DEV/PTS/N" -> N, else -1 (any case). */
static int syscall_pty_path(const char* path) {
    static const char ptmx[] = "/DEV/PTMX", pts[] = "/DEV/PTS/";
    unsigned int i = 0;
    for (; ptmx[i]; i++) {
        char c = path[i] >= 'a' && path[i] <= 'z' ? (char)(path[i] - 32) : path[i];
        if (c != ptmx[i]) break;
    }
    if (!ptmx[i] && !path[i]) return -2;
    for (i = 0; pts[i]; i++) {
        char c = path[i] >= 'a' && path[i] <= 'z' ? (char)(path[i] - 32) : path[i];
        if (c != pts[i]) return -1;
    }
    int n = 0;
    if (!path[i]) return -1;
    for (; path[i]; i++) {
        if (path[i] < '0' || path[i] > '9' || n > 1000) return -1;
        n = n * 10 + (path[i] - '0');
    }
    return n;
}

/* Device files (case-insensitive like the rest of the filesystem). */
static int syscall_device_for_path(const char* path) {
    static const char* names[] = { "/DEV/NULL", "/DEV/ZERO", "/DEV/INPUT", "/DEV/RANDOM", "/DEV/URANDOM" };
    static const int devices[] = { FD_DEVICE_NULL, FD_DEVICE_ZERO, FD_DEVICE_INPUT,
                                   FD_DEVICE_RANDOM, FD_DEVICE_RANDOM };
    for (int d = 0; d < 5; d++) {
        const char* a = path;
        const char* b = names[d];
        while (*a && *b) {
            char c = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a;
            if (c != *b) break;
            a++;
            b++;
        }
        if (!*a && !*b) return devices[d];
    }
    return 0;
}

/* "/DEV/SHM/NAME" (any case): the NAME part, else 0. */
static const char* syscall_shm_name(const char* path) {
    static const char prefix[] = "/DEV/SHM/";
    for (unsigned int i = 0; prefix[i]; i++) {
        char c = path[i] >= 'a' && path[i] <= 'z' ? (char)(path[i] - 32) : path[i];
        if (c != prefix[i]) return (const char*)0;
    }
    return path + sizeof(prefix) - 1u;
}

static fd_table_t* g_fds;
static const char* g_pipe_input;
static unsigned int g_pipe_input_len;
static unsigned int g_pipe_input_pos;
static char* g_pipe_output;
static unsigned int g_pipe_output_capacity;
static unsigned int g_pipe_output_len;
static int g_pipe_active;
/* Where standard error goes while g_pipe_active (SYSCALL_PIPE_ERR_*). */
static int g_pipe_err_mode;
static char* g_pipe_err;
static unsigned int g_pipe_err_capacity;
static unsigned int g_pipe_err_len;
/* Spools stand in for the buffers above when set (see syscall_spool_t). */
static syscall_spool_t* g_pipe_input_spool;
static syscall_spool_t* g_pipe_output_spool;
static syscall_spool_t* g_pipe_err_spool;

static int pipe_has_input(void) { return g_pipe_input || g_pipe_input_spool; }
static int pipe_has_output(void) { return g_pipe_output || g_pipe_output_spool; }

#define DEFERRED_CONSOLE_CAPACITY 4096
typedef struct {
    char value;
    unsigned char is_error;
} deferred_console_char_t;
static deferred_console_char_t* g_deferred_console;
static unsigned int g_deferred_console_length;
static int g_keyboard_event_extended;

static int syscall_find_fd_slot(unsigned int owner, int fd_num) {
    if (fd_num < 0) return -1;
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == owner && g_fds[i].fd_num == fd_num) {
            return i;
        }
    }
    return -1;
}

static int syscall_alloc_fd_slot(void) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (!g_fds[i].in_use) return i;
    }
    return -1;
}

static int syscall_alloc_fd_num(unsigned int owner) {
    for (int fd = 3; fd < FD_NUM_LIMIT; fd++) {
        if (syscall_find_fd_slot(owner, fd) < 0) return fd;
    }
    return -1;
}

typedef struct {
    unsigned int d_ino;
    unsigned char d_type;
    char d_name[128];
} sys_dirent_t;

static sys_dirent_t* g_listdir_out;
static unsigned int g_listdir_cap;
static unsigned int g_listdir_cnt;
static unsigned int g_listdir_skip;   /* entries still to pass over */
static unsigned int g_listdir_index;  /* index of the next entry seen */

static void syscall_listdir_cb(const char* name, unsigned int size, unsigned char is_dir) {
    (void)size;
    if (!g_listdir_out || g_listdir_cnt >= g_listdir_cap || !name) return;
    g_listdir_index++;
    if (g_listdir_skip) { g_listdir_skip--; return; }
    sys_dirent_t* ent = &g_listdir_out[g_listdir_cnt++];
    ent->d_ino = g_listdir_index;
    ent->d_type = is_dir ? 4u : 8u; /* DT_DIR=4, DT_REG=8 */
    unsigned int i = 0;
    while (name[i] && i < sizeof(ent->d_name) - 1u) {
        ent->d_name[i] = name[i];
        i++;
    }
    ent->d_name[i] = '\0';
}

static void syscall_close_fd_slot(int slot) {
    if (slot < 0 || slot >= MAX_FDS || !g_fds[slot].in_use) return;
    if (g_fds[slot].pipe) {
        pipe_buf_t* p = g_fds[slot].pipe;
        if (g_fds[slot].pipe_write) p->writers--;
        else p->readers--;
        if (p->readers <= 0 && p->writers <= 0) {
            free(p);
        }
    }
    if (g_fds[slot].sock) sock_release(g_fds[slot].sock - 1);
    if (g_fds[slot].device == FD_DEVICE_INPUT) input_unref(g_fds[slot].cursor);
    if (g_fds[slot].shm) shm_unref(g_fds[slot].shm - 1);
    if (g_fds[slot].pty) {
        int id = g_fds[slot].pty - 1, master = g_fds[slot].pty_master;
        unsigned int closer = g_fds[slot].owner;
        memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
        pty_unref(id, master, closer);
        return;
    }
    if (g_fds[slot].unix_sock) {
        int id = g_fds[slot].unix_sock - 1;
        memset(&g_fds[slot], 0, sizeof(g_fds[slot]));   /* free before unref: it can close more */
        unix_unref(id);
        return;
    }
    /* In-place writes are made durable when the descriptor is closed. */
    if (g_fds[slot].written) (void)vfs_sync();
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
}

static int path_char_equal(char a, char b) {
    if (a >= 'a' && a <= 'z') a = (char)(a - 32);
    if (b >= 'a' && b <= 'z') b = (char)(b - 32);
    return a == b;
}

/* Open descriptors name their file by path: follow a rename (of the file or
 * of a directory above it) so they keep referring to the same file. */
static void syscall_rename_open_paths(const char* from, const char* to) {
    unsigned int from_len = strlen(from), to_len = strlen(to);
    for (int i = 0; i < MAX_FDS; i++) {
        if (!g_fds[i].in_use || g_fds[i].pipe || g_fds[i].sock || g_fds[i].shm || g_fds[i].unix_sock ||
            g_fds[i].pty) continue;
        char* p = g_fds[i].path;
        unsigned int len = strlen(p), k = 0;
        while (k < from_len && k < len && path_char_equal(p[k], from[k])) k++;
        if (k != from_len || (len != from_len && p[from_len] != '/')) continue;
        if (to_len + (len - from_len) >= sizeof(g_fds[i].path)) continue;
        char renamed[sizeof(g_fds[i].path)];
        memcpy(renamed, to, to_len);
        memcpy(renamed + to_len, p + from_len, len - from_len + 1);
        memcpy(p, renamed, to_len + (len - from_len) + 1);
    }
}

/* A descriptor copy (dup, fork) shares the pipe or socket of the original. */
static void syscall_fd_add_ref(int slot) {
    if (g_fds[slot].pipe) {
        if (g_fds[slot].pipe_write) g_fds[slot].pipe->writers++;
        else g_fds[slot].pipe->readers++;
    }
    if (g_fds[slot].sock) sock_ref(g_fds[slot].sock - 1);
    if (g_fds[slot].device == FD_DEVICE_INPUT) input_ref(g_fds[slot].cursor);
    if (g_fds[slot].shm) shm_ref(g_fds[slot].shm - 1);
    if (g_fds[slot].unix_sock) unix_ref(g_fds[slot].unix_sock - 1);
    if (g_fds[slot].pty) pty_ref(g_fds[slot].pty - 1, g_fds[slot].pty_master);
}

/* Stops every process with the slave of pty `id` open, except two (pty.c:
 * the interrupt keys spare the session leader, a hang-up the closer). */
void syscall_pty_stop_users(int id, unsigned int spare, unsigned int spare2, int exit_status) {
    unsigned int stopped[16];
    unsigned int count = 0;
    for (int i = 0; i < MAX_FDS; i++) {
        fd_table_t* f = &g_fds[i];
        if (!f->in_use || f->pty != id + 1 || f->pty_master) continue;
        unsigned int pid = f->owner;
        if (!pid || pid == INFLIGHT_OWNER || pid == spare || pid == spare2) continue;
        unsigned int k = 0;
        while (k < count && stopped[k] != pid) k++;
        if (k < count) continue;
        if (count < 16u) stopped[count++] = pid;
        (void)usercmd_kill_process(pid, exit_status);
    }
}

/* execve: the new program does not see FD_CLOEXEC descriptors. */
static void syscall_close_cloexec_fds(unsigned int pid) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == pid && g_fds[i].cloexec) syscall_close_fd_slot(i);
    }
}

static void syscall_clone_process_fds(unsigned int parent_pid, unsigned int child_pid) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == parent_pid) {
            int dst = syscall_alloc_fd_slot();
            if (dst < 0) break;
            g_fds[dst] = g_fds[i];
            g_fds[dst].owner = child_pid;
            syscall_fd_add_ref(dst);
        }
    }
}

// Kernel-owned physical-key event adapter for applications that need held-key
// state. Keep this separate from the keyboard module's shell character API so
// translated characters and module ABI details cannot consume or alter events.
/* Terminal registered by the shell; see terminal.h. */
static const cyk_terminal_ops_t* g_terminal;
/* O_NONBLOCK state of the console descriptors 0-2 (they have no fd slot). */
static unsigned int g_stdio_status_flags[3];

void terminal_register(const cyk_terminal_ops_t* ops) {
    g_terminal = ops;
}

const cyk_terminal_ops_t* terminal_get(void) {
    return g_terminal;
}

void syscall_terminal_program_reset(void) {
    g_stdio_status_flags[0] = g_stdio_status_flags[1] = g_stdio_status_flags[2] = 0;
    keyboard_irq_set_interrupt_key(1);
    syscall_sound_program_reset();
    if (g_terminal && g_terminal->program_reset) g_terminal->program_reset();
}

/* Mouse for the shell's terminal (xterm mouse reporting in text mode).
 * Coordinates are in a width x height grid. Returns 0 or -ENODEV. */
int terminal_mouse_poll(cyk_mouse_state_t* out, int width, int height) {
    cyk_mouse_driver_t* mouse = modload_get_mouse_driver();
    if (!mouse || !mouse->poll) return -19;
    if (mouse->set_bounds) mouse->set_bounds(width, height);
    return mouse->poll(out);
}

/* Sound drivers that provide streaming / continuous tones, if any. */
static cyk_sound_driver_t* g_stream_driver; /* driver with an open stream */

static cyk_sound_driver_t* syscall_find_sound_driver(int cap) {
    cyk_sound_driver_t* drivers[8];
    int count = modload_get_all_sound_drivers(drivers, 8);
    for (int i = 0; i < count; i++) {
        cyk_sound_driver_t* d = drivers[i];
        if (!d || !d->get_caps || !(d->get_caps() & cap)) continue;
        if (cap == SOUND_CAP_STREAM && (!d->stream_open || !d->stream_write ||
                                        !d->stream_queued || !d->stream_close)) continue;
        if (cap == SOUND_CAP_SPEAKER && !d->tone_set) continue;
        return d;
    }
    return (cyk_sound_driver_t*)0;
}

/* Silences audio a program left running. Called before and after programs. */
void syscall_sound_program_reset(void) {
    if (g_stream_driver) {
        g_stream_driver->stream_close();
        g_stream_driver = (cyk_sound_driver_t*)0;
    }
    cyk_sound_driver_t* speaker = syscall_find_sound_driver(SOUND_CAP_SPEAKER);
    if (speaker) speaker->tone_set(0);
}

static void syscall_console_write(const char* data, unsigned int length, int is_error) {
    if (g_terminal && g_terminal->write) {
        g_terminal->write(data, length, is_error);
        return;
    }
    for (unsigned int i = 0; i < length; i++) {
        if (is_error) {
            char text[2] = { data[i], '\0' };
            print_color_string(text, VGA_RED);
        } else {
            print_char(data[i]);
        }
    }
}

static int syscall_try_key_event(void) {
    for (unsigned int pass = 0; pass < 2; ++pass) {
        int scancode;
        while ((scancode = keyboard_irq_read_scancode()) >= 0) {
            unsigned char raw = (unsigned char)scancode;
            if (raw == 0xE0) {
                g_keyboard_event_extended = 1;
                continue;
            }
            if (raw == 0xE1) {
                g_keyboard_event_extended = 0;
                continue;
            }

            unsigned int key_id = (g_keyboard_event_extended ? 128u : 0u) +
                                  (raw & 0x7Fu) + 1u;
            g_keyboard_event_extended = 0;
            if (raw & 0x80u) return (int)(0x100u + key_id);
            return (int)key_id;
        }
        if (pass == 0) usb_poll();
    }
    return -1;
}

static int syscall_graphics_mode_active(void) {
    cyk_display_driver_t* dpy = modload_get_display_driver();
    return dpy && dpy->get_mode && dpy->get_mode() != 0;
}

static void syscall_defer_console_write(const char* data, unsigned int length,
                                        int is_error) {
    for (unsigned int i = 0; i < length &&
         g_deferred_console_length < DEFERRED_CONSOLE_CAPACITY; i++) {
        deferred_console_char_t* item = &g_deferred_console[g_deferred_console_length++];
        item->value = data[i];
        item->is_error = is_error ? 1 : 0;
    }
}

/* Set when a ring-0 program received the framebuffer address and may have
 * written text VRAM directly; the console's copy is dropped when it ends. */
static int g_framebuffer_handed_out;

/* ---- Display ownership --------------------------------------------------
 * One process at a time may map the linear framebuffer (SYS_GFX_MAP): a
 * display server. While it holds the screen, other processes cannot change
 * the mode or draw through the display syscalls, and when it ends - exit,
 * Ctrl+C, fault, or a task that disappears - the screen returns to text. */
#define DISPLAY_MAP_MAX 0x2000000u   /* map at most 32 MiB of video memory */
static unsigned int g_display_owner;            /* PID, 0 when nobody holds the screen */
static int g_display_owner_is_task;             /* owner is a scheduler task (fork child) */
static paging_space_t* g_display_map_space;     /* address space holding the mapping */
static unsigned int g_display_map_address;
static unsigned int g_display_map_size;
static unsigned int g_display_map_physical;

/* Ends ownership. The mapping is removed from every address space that has
 * it - the owner and its forked children - so nothing can write to video
 * memory once the text console (or the next owner) uses it again. */
static void syscall_display_release(void) {
    if (g_display_map_size) paging_revoke_device(g_display_map_physical, g_display_map_size);
    g_display_map_physical = 0;
    g_display_owner = 0;
    g_display_owner_is_task = 0;
    g_display_map_space = (void*)0;
    g_display_map_address = 0;
    g_display_map_size = 0;
}

static paging_space_t* syscall_current_space(void) {
    paging_space_t* space = sched_get_current_vm_space();
    return space ? space : paging_get_active_address_space();
}

/* Gives the screen and the keyboard back to the text console. */
void syscall_restore_console(void) {
    input_release_grab();
    syscall_display_release();
    console_set_suspended(0);   /* the mode switch below clears the screen */
    cyk_display_driver_t* dpy = modload_get_display_driver();
    if (dpy && dpy->get_mode && dpy->get_mode() != 0) dpy->set_mode(0);
    console_text_changed();
}

/* True when another, still running process holds the screen. */
static int syscall_display_busy(void) {
    if (!g_display_owner || g_display_owner == usercmd_current_pid()) return 0;
    if (g_display_owner_is_task && !sched_pid_alive(g_display_owner)) {
        syscall_restore_console();   /* the owner vanished without cleanup */
        return 0;
    }
    return 1;
}

static void syscall_display_process_exited(unsigned int pid) {
    if (pid && pid == g_display_owner) {
        syscall_restore_console();
        syscall_flush_deferred_console();
    }
}

static int syscall_display_map(registers_t* regs, unsigned int* size_out) {
    cyk_display_driver_t* dpy = modload_get_display_driver();
    if ((regs->cs & 3u) == 0) return -EPERM;   /* ring 0 uses SYS_GFX_FRAMEBUF */
    if (!dpy || !dpy->get_linear_framebuffer) return -ENODEV;
    if (syscall_display_busy()) return -EBUSY;
    unsigned int physical, size;
    if (dpy->get_linear_framebuffer(&physical, &size) != 0) return -EINVAL;   /* no linear mode */
    if (size > DISPLAY_MAP_MAX) size = DISPLAY_MAP_MAX;
    unsigned int pid = usercmd_current_pid();
    paging_space_t* space = syscall_current_space();
    unsigned int address;
    if (g_display_owner == pid && g_display_map_address && g_display_map_space == space) {
        address = g_display_map_address;   /* already mapped */
        size = g_display_map_size;
    } else {
        if (g_display_owner == pid && g_display_map_size)
            paging_revoke_device(g_display_map_physical, g_display_map_size);   /* stale copies */
        address = usercmd_map_device(physical, size);
        if (!address) return -ENOMEM;
    }
    g_display_map_physical = physical;
    g_display_owner = pid;
    g_display_owner_is_task = sched_current_pid() > 1u;
    g_display_map_space = space;
    g_display_map_address = address;
    g_display_map_size = size;
    console_set_suspended(1);
    if (size_out) *size_out = size;
    return (int)address;
}

static int syscall_display_unmap(void) {
    if (!g_display_owner || g_display_owner != usercmd_current_pid()) return -EINVAL;
    syscall_display_release();
    return 0;
}

/* Ends the current forked task: its descriptors, screen ownership and
 * address space go with it. */
static void syscall_exit_current_task(int exit_code) __attribute__((noreturn));
static void syscall_exit_current_task(int exit_code) {
    unsigned int pid = sched_current_pid();
    if (sched_current_is_thread()) {
        /* A thread ending the whole process (exit(), a fault): the process's
         * first task does the cleanup when it is stopped in turn. Being
         * stopped for that reason ends only this thread. */
        if (!sched_current_kill_requested())
            (void)usercmd_kill_process(pid, exit_code ? exit_code : 0x100);
        sched_exit(exit_code);
    }
    sched_end_group_threads(pid);
    syscall_close_process_fds(pid);
    paging_space_t* space = sched_get_current_vm_space();
    sched_set_current_vm_space((void*)0);
    paging_switch_address_space((void*)0);
    if (space) paging_destroy_address_space(space);
    sched_exit(exit_code);
}

static void syscall_print_hex(unsigned int value) {
    static const char digits[] = "0123456789ABCDEF";
    char text[11] = "0x00000000";
    for (unsigned int i = 0; i < 8u; i++) text[2 + i] = digits[(value >> ((7u - i) * 4u)) & 0xFu];
    print_string(text);
}

static int syscall_user_range_valid(const registers_t* regs,
                                    unsigned int address,
                                    unsigned int length);

static void syscall_signal_save_context(syscall_ucontext_t* context,
                                        const registers_t* regs,
                                        unsigned int old_mask) {
    memset(context, 0, sizeof(*context));
    context->mcontext.gregs[0] = regs->gs;
    context->mcontext.gregs[1] = regs->fs;
    context->mcontext.gregs[2] = GDT_USER_DATA;
    context->mcontext.gregs[3] = regs->ds;
    context->mcontext.gregs[4] = regs->edi;
    context->mcontext.gregs[5] = regs->esi;
    context->mcontext.gregs[6] = regs->ebp;
    context->mcontext.gregs[7] = regs->useresp;
    context->mcontext.gregs[8] = regs->ebx;
    context->mcontext.gregs[9] = regs->edx;
    context->mcontext.gregs[10] = regs->ecx;
    context->mcontext.gregs[11] = regs->eax;
    context->mcontext.gregs[12] = regs->int_no;
    context->mcontext.gregs[13] = regs->err_code;
    context->mcontext.gregs[14] = regs->eip;
    context->mcontext.gregs[15] = regs->cs;
    context->mcontext.gregs[16] = regs->eflags;
    context->mcontext.gregs[17] = regs->useresp;
    context->mcontext.gregs[18] = regs->ss;
    context->sigmask = old_mask;
}

static void syscall_signal_exit(int exit_code) __attribute__((noreturn));
static void syscall_signal_exit(int exit_code) {
    if (sched_current_pid() <= 1u && usercmd_is_app_started()) {
        usercmd_terminate(exit_code);
        for (;;) __asm__ volatile("sti; hlt");
    }
    syscall_exit_current_task(exit_code);
}

static void syscall_signal_deliver(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || !sched_get_current_vm_space())
        return;

    int signal;
    sched_signal_action_t action;
    unsigned int old_mask;
    while (sched_signal_take(&signal, &action, &old_mask)) {
        if (action.handler == 1u) {
            sched_signal_restore_mask(old_mask);
            continue;
        }
        if (action.handler == 0u) {
            if (signal == 17 || signal == 18 || signal == 23 || signal == 28) {
                sched_signal_restore_mask(old_mask);
                continue;
            }
            syscall_signal_exit(128 + signal);
        }

        unsigned int user_stack = regs->useresp;
        if (user_stack < sizeof(syscall_signal_frame_t) + 15u ||
            !syscall_user_range_valid(regs, action.handler, 1u) ||
            !syscall_user_range_valid(regs, action.restorer, 1u)) {
            syscall_signal_exit(128 + 11);
        }
        unsigned int frame_address =
            (user_stack - (unsigned int)sizeof(syscall_signal_frame_t) - 15u) & ~15u;
        if (!syscall_user_range_valid(regs, frame_address,
                                      sizeof(syscall_signal_frame_t)) ||
            !paging_user_range_writable(frame_address,
                                        sizeof(syscall_signal_frame_t)))
            syscall_signal_exit(128 + 11);

        syscall_signal_frame_t* frame = (syscall_signal_frame_t*)frame_address;
        memset(frame, 0, sizeof(*frame));
        frame->restorer = action.restorer;
        frame->signal = signal;
        frame->info_address = frame_address +
            (unsigned int)offsetof(syscall_signal_frame_t, info);
        frame->context_address = frame_address +
            (unsigned int)offsetof(syscall_signal_frame_t, context);
        frame->info.signo = signal;
        frame->info.code = 0;
        syscall_signal_save_context(&frame->context, regs, old_mask);
        frame->context.mcontext.fpregs =
            frame_address + (unsigned int)offsetof(syscall_signal_frame_t, context) +
            (unsigned int)offsetof(syscall_ucontext_t, fpstate);
        frame->context.stack.flags = 2;

        regs->useresp = frame_address;
        regs->eip = action.handler;
        if (action.flags & 4) {
            ((unsigned int*)frame_address)[2] = frame->info_address;
            ((unsigned int*)frame_address)[3] = frame->context_address;
        }
        return;
    }
}

static int syscall_signal_return(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || regs->useresp < sizeof(syscall_signal_frame_t) - 4u)
        return -EFAULT;
    unsigned int frame_address = regs->useresp - 4u;
    if (!syscall_user_range_valid(regs, frame_address,
                                  sizeof(syscall_signal_frame_t)))
        return -EFAULT;
    syscall_signal_frame_t* frame = (syscall_signal_frame_t*)frame_address;
    syscall_ucontext_t* context = &frame->context;
    unsigned int* g = context->mcontext.gregs;
    unsigned int eip = g[14];
    unsigned int useresp = g[17];
    if (!syscall_user_range_valid(regs, eip, 1u) || useresp < 4u ||
        !paging_user_range_writable(useresp - 1u, 1u))
        return -EFAULT;

    regs->edi = g[4];
    regs->esi = g[5];
    regs->ebp = g[6];
    regs->ebx = g[8];
    regs->edx = g[9];
    regs->ecx = g[10];
    regs->eax = g[11];
    regs->eip = eip;
    regs->useresp = useresp;
    regs->cs = GDT_USER_CODE;
    regs->ss = GDT_USER_DATA;
    regs->ds = GDT_USER_DATA;
    regs->eflags = (g[16] & 0x00000CD5u) | 0x202u;
    sched_signal_restore_mask(context->sigmask);
    return 0;
}

void syscall_exit_if_killed(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || !sched_get_current_vm_space()) return;
    int status = sched_current_kill_requested();
    if (status) syscall_exit_current_task(status);   /* 128 + the signal it stands in for */
    syscall_signal_deliver(regs);
}

void syscall_exit_faulted_task(registers_t* regs) {
    unsigned int cr2;
    __asm__ volatile("movl %%cr2, %0" : "=r"(cr2));
    print_color_string("Process ", VGA_RED);
    syscall_print_hex(sched_current_pid());
    print_color_string(" stopped after CPU exception: vector ", VGA_RED);
    syscall_print_hex(regs->int_no);
    print_string(", EIP ");
    syscall_print_hex(regs->eip);
    if (regs->int_no == 14u) {
        print_string(", CR2 ");
        syscall_print_hex(cr2);
    }
    print_char('\n');
    syscall_exit_current_task(128 + (int)regs->int_no);
}

void syscall_flush_deferred_console(void) {
    if (g_framebuffer_handed_out) {
        g_framebuffer_handed_out = 0;
        console_text_changed();
    }
    if (syscall_graphics_mode_active()) return;
    console_flush_held();
    unsigned int length = g_deferred_console_length;
    g_deferred_console_length = 0;
    for (unsigned int i = 0; i < length; i++) {
        deferred_console_char_t* item = &g_deferred_console[i];
        syscall_console_write(&item->value, 1u, item->is_error);
    }
}

/* ---- Working directories ----
 * The filesystem's own working directory is CykShell's (the shell and the
 * kernel use it directly, as process 0). A program starts in its parent's
 * directory: until it calls chdir it has no record here and uses the
 * shell's, which cannot change while the program runs; a forked child copies
 * its parent's record. chdir in a program changes only its own record, and
 * the record goes when the process ends. */
#define CWD_RECORDS (SCHED_MAX_TASKS + 8)
typedef struct {
    unsigned int pid;      /* 0: free */
    char path[128];
} cwd_record_t;
static cwd_record_t* g_cwds;

static cwd_record_t* syscall_cwd_record(unsigned int pid, int create) {
    if (!pid) return (cwd_record_t*)0;
    if (!g_cwds) {
        if (!create) return (cwd_record_t*)0;
        g_cwds = (cwd_record_t*)kcalloc(CWD_RECORDS, sizeof(cwd_record_t));
        if (!g_cwds) return (cwd_record_t*)0;
    }
    cwd_record_t* free_record = (cwd_record_t*)0;
    for (int i = 0; i < CWD_RECORDS; i++) {
        if (g_cwds[i].pid == pid) return &g_cwds[i];
        if (!g_cwds[i].pid && !free_record) free_record = &g_cwds[i];
    }
    if (!create || !free_record) return (cwd_record_t*)0;
    free_record->pid = pid;
    return free_record;
}

/* The working directory of `pid`; returns its length or -1. */
static int syscall_getcwd_of(unsigned int pid, char* out, unsigned int capacity) {
    cwd_record_t* record = syscall_cwd_record(pid, 0);
    if (!record) return vfs_getcwd(out, capacity);
    unsigned int length = strlen(record->path);
    if (!out || capacity <= length) return -1;
    memcpy(out, record->path, length + 1);
    return (int)length;
}

static void syscall_copy_cwd(unsigned int parent, unsigned int child) {
    cwd_record_t* from = syscall_cwd_record(parent, 0);
    if (!from) return;   /* the child also falls back to the shell's directory */
    char path[128];
    memcpy(path, from->path, sizeof(path));
    cwd_record_t* to = syscall_cwd_record(child, 1);
    if (to) memcpy(to->path, path, sizeof(path));
}

/* Resolves "." and ".." and repeated separators in an absolute path,
 * keeping the case of the names. */
static int syscall_normalize_path(const char* path, char output[128]) {
    unsigned int out = 1, pos = 0;
    output[0] = '/';
    while (path[pos]) {
        while (path[pos] == '/' || path[pos] == '\\') pos++;
        if (!path[pos]) break;
        unsigned int start = pos;
        while (path[pos] && path[pos] != '/' && path[pos] != '\\') pos++;
        unsigned int n = pos - start;
        if (n == 1 && path[start] == '.') continue;
        if (n == 2 && path[start] == '.' && path[start + 1] == '.') {
            while (out > 1 && output[out - 1] != '/') out--;
            if (out > 1) out--;
            continue;
        }
        unsigned int separator = out > 1 ? 1u : 0u;
        if (out + separator + n >= 128u) return -1;
        if (separator) output[out++] = '/';
        memcpy(output + out, path + start, n);
        out += n;
    }
    output[out] = 0;
    return 0;
}

void syscall_close_process_fds(unsigned int owner) {
    if (owner == 0) return;
    cwd_record_t* cwd = syscall_cwd_record(owner, 0);
    if (cwd) cwd->pid = 0;
    syscall_display_process_exited(owner);
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == owner) {
            syscall_close_fd_slot(i);
        }
    }
}

/* User paths may be longer than the 128-byte kernel form as long as they
 * shrink to fit once "." and ".." are resolved, as compiler search paths
 * such as /usr/lib/gcc/<target>/<ver>/../../../../include/... do. */
#define SYSCALL_USER_PATH_MAX 256u

static int syscall_absolute_path(const char* path, char output[128]) {
    if (!path || !path[0]) return -1;
    /* Bound the scan so a malformed path cannot run into unrelated memory. */
    unsigned int length = 0;
    while (length < SYSCALL_USER_PATH_MAX && path[length]) length++;
    if (length == SYSCALL_USER_PATH_MAX) return -1;
    if (path[0] == '/' || path[0] == '\\') {
        if (length < 128) {
            memcpy(output, path, length + 1);
            return 0;
        }
        return syscall_normalize_path(path, output);
    }

    char cwd[128];
    int cwd_length = syscall_getcwd_of(usercmd_current_pid(), cwd, sizeof(cwd));
    if (cwd_length < 0) return -1;
    unsigned int separator = cwd_length > 1 ? 1 : 0;
    if ((unsigned int)cwd_length + separator + length < 128) {
        memcpy(output, cwd, (unsigned int)cwd_length);
        unsigned int offset = (unsigned int)cwd_length;
        if (separator) output[offset++] = '/';
        memcpy(output + offset, path, length + 1);
        return 0;
    }
    char joined[128 + SYSCALL_USER_PATH_MAX + 1];
    memcpy(joined, cwd, (unsigned int)cwd_length);
    unsigned int offset = (unsigned int)cwd_length;
    if (separator) joined[offset++] = '/';
    memcpy(joined + offset, path, length + 1);
    return syscall_normalize_path(joined, output);
}

/* A path naming a directory, where POSIX allows trailing slashes
 * (mkdir("a/b/")): the absolute path without them. */
static int syscall_dir_path(const char* path, char output[128]) {
    if (syscall_absolute_path(path, output) != 0) return -1;
    unsigned int length = strlen(output);
    while (length > 1 && (output[length - 1] == '/' || output[length - 1] == '\\')) output[--length] = '\0';
    return 0;
}

static int syscall_user_range_valid(const registers_t* regs,
                                    unsigned int address,
                                    unsigned int length) {
    if ((regs->cs & 3u) == 0) return 1; /* Legacy kernel-mode callers. */
    return paging_user_range_valid(address, length);
}

/* For buffers the kernel writes: read-only pages (mprotect) fail here with
 * EFAULT instead of faulting in the kernel. */
static int syscall_user_range_writable(const registers_t* regs,
                                       unsigned int address,
                                       unsigned int length) {
    if ((regs->cs & 3u) == 0) return 1;
    return paging_user_range_writable(address, length);
}

static int syscall_user_string_valid(const registers_t* regs,
                                     const char* string,
                                     unsigned int maximum) {
    if (!string) return 0;
    if ((regs->cs & 3u) == 0) return 1;
    unsigned int address = (unsigned int)string;
    for (unsigned int i = 0; i < maximum; i++) {
        if (address > 0xFFFFFFFFu - i ||
            !paging_user_range_valid(address + i, 1)) return 0;
        if (string[i] == '\0') return 1;
    }
    return 0;
}

static int syscall_validate_user_arguments(const registers_t* regs,
                                          unsigned int number,
                                          unsigned int a1,
                                          unsigned int a2,
                                          unsigned int a3,
                                          unsigned int a4) {
    if ((regs->cs & 3u) == 0) return 1;

    /* Validate every user pointer before the dispatcher dereferences it. Keep
     * this list next to the ABI switch so adding a pointer-bearing syscall
     * requires an explicit range or bounded-string rule here. */
    switch (number) {
        case SYS_PRINT_STRING:
        case SYS_OPEN:
        case SYS_UNLINK:
        case SYS_CHDIR:
        case SYS_MKDIR:
        case SYS_RMDIR:
        case SYS_FAT_READ:
        case SYS_FAT_WRITE:
        case SYS_FAT_DELETE:
        case SYS_VFS_READ_FILE:
        case SYS_VFS_WRITE_FILE:
        case SYS_STAT:
        case SYS_CHMOD:
        case SYS_CHOWN:
        case SYS_ACCESS:
        case SYS_CYK_MKDIR:
        case SYS_CYK_RMDIR:
        case SYS_CYK_CHDIR:
        case SYS_EXECVE:
        case SYS_TRUNCATE:
        case SYS_RENAME:
            if (number == SYS_RENAME &&
                !syscall_user_string_valid(regs, (const char*)a2, SYSCALL_USER_PATH_MAX)) return 0;
            if (!syscall_user_string_valid(regs, (const char*)a1,
                    number == SYS_PRINT_STRING ? 4096u : SYSCALL_USER_PATH_MAX)) return 0;
            break;
        default:
            break;
    }

    switch (number) {
        case SYS_SIGACTION:
            return (!a2 || syscall_user_range_valid(regs, a2, sizeof(syscall_sigaction_t))) &&
                   (!a3 || syscall_user_range_writable(regs, a3, sizeof(syscall_sigaction_t)));
        case SYS_SIGPROCMASK:
            return (!a2 || syscall_user_range_valid(regs, a2, sizeof(unsigned int))) &&
                   (!a3 || syscall_user_range_writable(regs, a3, sizeof(unsigned int)));
        case SYS_SIGPENDING:
            return syscall_user_range_writable(regs, a1, sizeof(unsigned int));
        case SYS_SIGSUSPEND:
            return syscall_user_range_valid(regs, a1, sizeof(unsigned int));
        case SYS_SOUND_STREAM_WRITE:
            return a2 <= 0x100000u && (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_TIME:
            return !a1 || syscall_user_range_writable(regs, a1, 4u);
        case SYS_MOUSE_POLL:
            return syscall_user_range_writable(regs, a1, sizeof(cyk_mouse_state_t));
        case SYS_GETTIMEOFDAY:
            return (!a1 || syscall_user_range_writable(regs, a1, 8u)) &&
                   (!a2 || syscall_user_range_writable(regs, a2, 8u));
        case SYS_CLOCK_GETTIME:
            return syscall_user_range_writable(regs, a2, 8u);
        case SYS_GETRANDOM:
            return a2 <= 0x10000u && (!a2 || syscall_user_range_writable(regs, a1, a2));
        case SYS_WAIT:
            return !a1 || syscall_user_range_writable(regs, a1, sizeof(int));
        case SYS_WAITPID:
            return !a2 || syscall_user_range_writable(regs, a2, sizeof(int));
        case SYS_PIPE:
            return syscall_user_range_writable(regs, a1, 2u * sizeof(int));
        case SYS_READ:
        case SYS_FAT_READ:
        case SYS_VFS_READ_FILE:
            return a3 <= SYS_FILE_IO_LIMIT &&
                   (!a3 || syscall_user_range_writable(regs, a2, a3));
        case SYS_WRITE:
        case SYS_FAT_WRITE:
        case SYS_VFS_WRITE_FILE:
            return a3 <= SYS_FILE_IO_LIMIT &&
                   (!a3 || syscall_user_range_valid(regs, a2, a3));
        case SYS_CYK_GETCWD:
            return a2 <= 128u && (!a2 || syscall_user_range_writable(regs, a1, a2));
        case SYS_GETCWD:
            /* Linux getcwd callers may pass PATH_MAX-sized buffers even
               though CykOS paths are currently limited to 128 bytes. GCC's
               libiberty retries with larger buffers when this syscall
               rejects the initial request, so validate a bounded range
               rather than requiring the buffer to be exactly path-sized. */
            return a2 <= SYS_FILE_IO_LIMIT &&
                   (!a2 || syscall_user_range_writable(regs, a1, a2));
        case SYS_STAT:
        case SYS_FSTAT:
            return syscall_user_range_writable(regs, a2, 13u * sizeof(unsigned int));
        case SYS_SOUND_PLAY_SAMPLE:
            return a2 <= SYS_FILE_IO_LIMIT &&
                   (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_GFX_INFO:
            return syscall_user_range_writable(regs, a1, 32u);
        case SYS_GFX_MAP:
            return !a1 || syscall_user_range_writable(regs, a1, 4u);
        case SYS_MMAP_ARGS:
            return syscall_user_range_valid(regs, a1, 6u * sizeof(unsigned int));
        case SYS_MEMFD_CREATE:
            return syscall_user_string_valid(regs, (const char*)a1, 256u);
        case SYS_SOCKETPAIR:
            return syscall_user_range_writable(regs, regs->esi, 2u * sizeof(int));
        case SYS_SENDMSG:
        case SYS_RECVMSG:
            return syscall_user_range_valid(regs, a2, 28u);
        case SYS_GFX_BITMAP: {
            if (!syscall_user_range_valid(regs, a2, sizeof(cyk_bitmap_t))) return 0;
            const cyk_bitmap_t* bitmap = (const cyk_bitmap_t*)a2;
            if (bitmap->height && bitmap->stride > 0xFFFFFFFFu / bitmap->height)
                return 0;
            unsigned int bytes = bitmap->stride * bitmap->height;
            return bytes <= 0x1000000u &&   /* a full 1280x1024 32-bit frame is 5 MiB */
                   (!bytes || syscall_user_range_valid(regs,
                       (unsigned int)bitmap->pixels, bytes));
        }
        case SYS_GFX_PALETTE: {
            unsigned int count = a1 & 0xFFFFu;
            return count <= 256u &&
                   (!count || syscall_user_range_valid(regs, a2, count * 3u));
        }
        default:
            (void)a4;
            return 1;
    }
}

/* ---- Spools ------------------------------------------------------------
 * What a pipeline stage or redirection writes, kept in page frames from the
 * page allocator: far more than the kernel heap (4 MiB) could hold, and no
 * contiguous memory needed. */
struct syscall_spool {
    unsigned int* frames;          /* physical frames, PAGE-sized each */
    unsigned int frame_count;
    unsigned int frame_capacity;
    unsigned int length;           /* bytes stored */
    unsigned int limit;            /* bytes; 0: keep nothing (discard) */
    int full;                      /* the limit was reached or memory ran out */
};

#define SPOOL_PAGE 4096u

syscall_spool_t* syscall_spool_create(unsigned int limit) {
    syscall_spool_t* sp = (syscall_spool_t*)kmalloc(sizeof(syscall_spool_t));
    if (!sp) return 0;
    memset(sp, 0, sizeof(*sp));
    sp->limit = limit;
    return sp;
}

void syscall_spool_destroy(syscall_spool_t* sp) {
    if (!sp) return;
    for (unsigned int i = 0; i < sp->frame_count; i++) paging_free_frame(sp->frames[i]);
    free(sp->frames);
    free(sp);
}

unsigned int syscall_spool_length(const syscall_spool_t* sp) {
    return sp ? sp->length : 0;
}

int syscall_spool_full(const syscall_spool_t* sp) {
    return sp && sp->full;
}

/* Appends up to n bytes; returns how many were taken (all of them for a
 * discarding spool). */
static unsigned int spool_append(syscall_spool_t* sp, const char* data, unsigned int n) {
    if (!sp->limit) return n;
    unsigned int done = 0;
    while (done < n) {
        if (sp->length >= sp->limit) { sp->full = 1; break; }
        unsigned int page = sp->length / SPOOL_PAGE, offset = sp->length % SPOOL_PAGE;
        if (page >= sp->frame_count) {
            if (sp->frame_count == sp->frame_capacity) {
                unsigned int capacity = sp->frame_capacity ? sp->frame_capacity * 2u : 16u;
                unsigned int* frames = (unsigned int*)kmalloc(capacity * sizeof(unsigned int));
                if (!frames) { sp->full = 1; break; }
                if (sp->frame_count) memcpy(frames, sp->frames, sp->frame_count * sizeof(unsigned int));
                free(sp->frames);
                sp->frames = frames;
                sp->frame_capacity = capacity;
            }
            unsigned int frame = paging_alloc_frame();
            if (!frame) { sp->full = 1; break; }
            sp->frames[sp->frame_count++] = frame;
        }
        unsigned int chunk = SPOOL_PAGE - offset;
        if (chunk > n - done) chunk = n - done;
        if (chunk > sp->limit - sp->length) chunk = sp->limit - sp->length;
        memcpy((char*)paging_frame_pointer(sp->frames[page]) + offset, data + done, chunk);
        sp->length += chunk;
        done += chunk;
    }
    return done;
}

unsigned int syscall_spool_read(const syscall_spool_t* sp, unsigned int offset, void* out, unsigned int n) {
    if (!sp || offset >= sp->length) return 0;
    if (n > sp->length - offset) n = sp->length - offset;
    unsigned int done = 0;
    while (done < n) {
        unsigned int page = (offset + done) / SPOOL_PAGE, in = (offset + done) % SPOOL_PAGE;
        unsigned int chunk = SPOOL_PAGE - in;
        if (chunk > n - done) chunk = n - done;
        memcpy((char*)out + done, (const char*)paging_frame_pointer(sp->frames[page]) + in, chunk);
        done += chunk;
    }
    return done;
}

/* Writes the spool to PATH (replacing it, or appended to it), one page at a
 * time. 0, or -1 when the file cannot be written. */
int syscall_spool_write_file(const char* path, const syscall_spool_t* sp, int append) {
    vfs_file_t file;
    int exists = vfs_find_file(path, &file) == 0;
    if (exists && (file.attributes & 0x10)) return -1;
    if (!exists || !append) {
        if (vfs_write_file(path, "", 0) != 0 || vfs_find_file(path, &file) != 0) return -1;
    }
    unsigned int offset = file.size;
    unsigned int length = syscall_spool_length(sp);
    if (!length) return 0;
    if (vfs_can_write_at(&file)) {
        for (unsigned int done = 0; done < length;) {
            unsigned int page = done / SPOOL_PAGE;
            unsigned int chunk = length - done < SPOOL_PAGE ? length - done : SPOOL_PAGE;
            if (vfs_write_at(&file, offset + done, paging_frame_pointer(sp->frames[page]), chunk) != (int)chunk)
                return -1;
            done += chunk;
            /* the entry may change as the file grows (its first block) */
            if (done < length && vfs_find_file(path, &file) != 0) return -1;
        }
        vfs_sync();
        return 0;
    }
    /* A driver without in-place writes: the whole file at once. */
    unsigned int total = offset + length;
    if (total < offset) return -1;
    char* data = (char*)kmalloc(total ? total : 1);
    if (!data) return -1;
    int ok = (!offset || vfs_read_at(&file, 0, data, offset) == (int)offset) &&
             syscall_spool_read(sp, 0, data + offset, length) == length &&
             vfs_write_file(path, data, total) == 0;
    free(data);
    return ok ? 0 : -1;
}

/* cp for the shell: copies SRC over DST through a spool, so a file of any
 * size is copied whole. The number of bytes copied, or -1. */
int syscall_copy_file(const char* src, const char* dst) {
    vfs_file_t file;
    if (vfs_find_file(src, &file) != 0 || (file.attributes & 0x10) || file.size > 0x7FFFFFFFu) return -1;
    syscall_spool_t* sp = syscall_spool_create(0xFFFFFFFFu);
    char* chunk = (char*)kmalloc(SPOOL_PAGE);
    int ok = sp && chunk;
    unsigned int offset = 0;
    while (ok && offset < file.size) {
        unsigned int n = file.size - offset < SPOOL_PAGE ? file.size - offset : SPOOL_PAGE;
        int got = vfs_read_at(&file, offset, chunk, n);
        if (got <= 0 || spool_append(sp, chunk, (unsigned int)got) != (unsigned int)got) ok = 0;
        else offset += (unsigned int)got;
    }
    if (ok && syscall_spool_write_file(dst, sp, 0) != 0) ok = 0;
    if (chunk) free(chunk);
    syscall_spool_destroy(sp);
    return ok ? (int)offset : -1;
}

void syscall_pipe_begin(const char* input, unsigned int input_len, char* output, unsigned int output_capacity) {
    g_pipe_input = input;
    g_pipe_input_len = input_len;
    g_pipe_input_pos = 0;
    g_pipe_output = output;
    g_pipe_output_capacity = output_capacity;
    g_pipe_output_len = 0;
    g_pipe_active = 1;
    g_pipe_err_mode = SYSCALL_PIPE_ERR_CONSOLE;
    g_pipe_input_spool = g_pipe_output_spool = g_pipe_err_spool = 0;
}

unsigned int syscall_pipe_end(void) {
    unsigned int output_len = g_pipe_output_len;
    g_pipe_input = 0;
    g_pipe_input_len = 0;
    g_pipe_input_pos = 0;
    g_pipe_output = 0;
    g_pipe_output_capacity = 0;
    g_pipe_output_len = 0;
    g_pipe_active = 0;
    g_pipe_err_mode = SYSCALL_PIPE_ERR_CONSOLE;
    g_pipe_input_spool = g_pipe_output_spool = g_pipe_err_spool = 0;
    return output_len;
}

/* The shell nests captures (a pipeline stage that runs $(...)): it saves the
 * whole state, sets its own and puts the old one back. */
void syscall_pipe_get_state(syscall_pipe_state_t* state) {
    state->input = g_pipe_input;
    state->input_len = g_pipe_input_len;
    state->input_pos = g_pipe_input_pos;
    state->output = g_pipe_output;
    state->output_capacity = g_pipe_output_capacity;
    state->output_len = g_pipe_output_len;
    state->active = g_pipe_active;
    state->err_mode = g_pipe_err_mode;
    state->err = g_pipe_err;
    state->err_capacity = g_pipe_err_capacity;
    state->err_len = g_pipe_err_len;
    state->input_spool = g_pipe_input_spool;
    state->output_spool = g_pipe_output_spool;
    state->err_spool = g_pipe_err_spool;
}

void syscall_pipe_set_state(const syscall_pipe_state_t* state) {
    g_pipe_input = state->input;
    g_pipe_input_len = state->input_len;
    g_pipe_input_pos = state->input_pos;
    g_pipe_output = state->output;
    g_pipe_output_capacity = state->output_capacity;
    g_pipe_output_len = state->output_len;
    g_pipe_active = state->active;
    g_pipe_err_mode = state->err_mode;
    g_pipe_err = state->err;
    g_pipe_err_capacity = state->err_capacity;
    g_pipe_err_len = state->err_len;
    g_pipe_input_spool = state->input_spool;
    g_pipe_output_spool = state->output_spool;
    g_pipe_err_spool = state->err_spool;
}

/* Writes to standard error, as the shell routed it. Returns 0 when the
 * data should go to the console instead. */
static int syscall_pipe_write_err(const char* data, unsigned int length) {
    if (!g_pipe_active) return 0;
    switch (g_pipe_err_mode) {
    case SYSCALL_PIPE_ERR_DISCARD:
        return 1;
    case SYSCALL_PIPE_ERR_OUTPUT:
        if (!pipe_has_output()) return 0;   /* stdout is the console too */
        syscall_pipe_write(data, length);
        return 1;
    case SYSCALL_PIPE_ERR_BUFFER: {
        if (g_pipe_err_spool) {
            spool_append(g_pipe_err_spool, data, length);
            return 1;
        }
        unsigned int available = g_pipe_err_capacity - g_pipe_err_len;
        unsigned int n = length < available ? length : available;
        if (g_pipe_err && n) memcpy(g_pipe_err + g_pipe_err_len, data, n);
        g_pipe_err_len += n;
        return 1;
    }
    default:
        return 0;
    }
}

/* Standard error as a program's write(2, ...) sees it: where the shell
 * routed it, else the console. */
void syscall_write_stderr(const char* data, unsigned int length) {
    if (!data || !length || syscall_pipe_write_err(data, length)) return;
    if (syscall_graphics_mode_active()) {
        syscall_defer_console_write(data, length, 1);
    } else {
        syscall_console_write(data, length, 1);
    }
}

unsigned int syscall_pipe_write(const char* data, unsigned int length) {
    if (!g_pipe_active || !data) return 0;
    if (g_pipe_output_spool) return spool_append(g_pipe_output_spool, data, length);
    if (!g_pipe_output) return 0;
    unsigned int available = g_pipe_output_capacity - g_pipe_output_len;
    unsigned int written = length < available ? length : available;
    memcpy(g_pipe_output + g_pipe_output_len, data, written);
    g_pipe_output_len += written;
    return written;
}

int syscall_pipe_read(char* data, unsigned int length) {
    if (!g_pipe_active || !pipe_has_input() || !data) return -1;
    if (g_pipe_input_spool) {
        unsigned int bytes = syscall_spool_read(g_pipe_input_spool, g_pipe_input_pos, data, length);
        g_pipe_input_pos += bytes;
        return (int)bytes;
    }
    unsigned int available = g_pipe_input_len - g_pipe_input_pos;
    unsigned int bytes = length < available ? length : available;
    memcpy(data, g_pipe_input + g_pipe_input_pos, bytes);
    g_pipe_input_pos += bytes;
    return (int)bytes;
}

int syscall_pipe_active(void) {
    return g_pipe_active;
}

int syscall_pipe_output_active(void) {
    return g_pipe_active && pipe_has_output();
}

/* Standard output is captured and can take no more: writes fail with
 * EPIPE, as when a pipe's reader has gone, so a program writing without
 * end ("yes | head") stops. */
static int pipe_output_full(void) {
    if (g_pipe_output_spool) return syscall_spool_full(g_pipe_output_spool);
    return g_pipe_output && g_pipe_output_len >= g_pipe_output_capacity;
}

/* ===================================================================== */
/* Socket helpers                                                         */
/* ===================================================================== */
#define SOCKADDR_IN_LEN 16u
#define MSG_PEEK_FLAG     0x02u
#define MSG_DONTWAIT_FLAG 0x40u

static int syscall_fd_socket(int fd, int* nonblock) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot < 0) return -NET_EBADF;
    if (!g_fds[slot].sock) return -NET_ENOTSOCK;
    if (nonblock) *nonblock = (g_fds[slot].flags & OPEN_NONBLOCK) != 0;
    return g_fds[slot].sock - 1;
}

/* struct sockaddr_in: u16 family (host order), u16 port, u32 addr (network order). */
static int syscall_read_sockaddr(const registers_t* regs, unsigned int addr, unsigned int len,
                                 unsigned int* ip, unsigned short* port) {
    if (!addr) return -NET_EFAULT;
    if (len < 8u) return -NET_EINVAL;
    if (!syscall_user_range_valid(regs, addr, 8u)) return -NET_EFAULT;
    const unsigned char* a = (const unsigned char*)addr;
    if ((unsigned int)(a[0] | (a[1] << 8)) != 2u) return -NET_EAFNOSUPPORT;
    *port = (unsigned short)((a[2] << 8) | a[3]);
    *ip = ((unsigned int)a[4] << 24) | ((unsigned int)a[5] << 16) |
          ((unsigned int)a[6] << 8) | a[7];
    return 0;
}

static int syscall_write_sockaddr(const registers_t* regs, unsigned int addr, unsigned int lenptr,
                                  unsigned int ip, unsigned short port) {
    if (!addr) return 0;
    if (!lenptr || !syscall_user_range_valid(regs, lenptr, 4u)) return -NET_EFAULT;
    unsigned int len = *(unsigned int*)lenptr;
    unsigned char sa[SOCKADDR_IN_LEN];
    memset(sa, 0, sizeof(sa));
    sa[0] = 2u;
    sa[2] = (unsigned char)(port >> 8);
    sa[3] = (unsigned char)port;
    sa[4] = (unsigned char)(ip >> 24);
    sa[5] = (unsigned char)(ip >> 16);
    sa[6] = (unsigned char)(ip >> 8);
    sa[7] = (unsigned char)ip;
    unsigned int n = len < SOCKADDR_IN_LEN ? len : SOCKADDR_IN_LEN;
    if (n && !syscall_user_range_valid(regs, addr, n)) return -NET_EFAULT;
    memcpy((void*)addr, sa, n);
    *(unsigned int*)lenptr = SOCKADDR_IN_LEN;
    return 0;
}

/* Creates a descriptor for socket `id`; releases the socket on failure. */
static int syscall_install_socket(int id, int nonblock) {
    unsigned int owner = usercmd_current_pid();
    int slot = syscall_alloc_fd_slot();
    int fd = syscall_alloc_fd_num(owner);
    if (slot < 0 || fd < 0) {
        sock_release(id);
        return -NET_EMFILE;
    }
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
    g_fds[slot].in_use = 1;
    g_fds[slot].owner = owner;
    g_fds[slot].fd_num = fd;
    g_fds[slot].flags = OPEN_RDWR | (nonblock ? OPEN_NONBLOCK : 0);
    g_fds[slot].sock = id + 1;
    return fd;
}

/* ---- Shared memory descriptors (shm.c) ---- */
#define SYS_MFD_CLOEXEC 1u   /* libc applies it with F_SETFD */
#define MMAP_SHARED     0x01
#define MMAP_PRIVATE    0x02
#define MMAP_ANONYMOUS  0x20
#define MMAP_PROT_WRITE 0x2

static int syscall_install_shm_fd(int slot, int fd_num, int id, unsigned int flags, const char* path) {
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
    g_fds[slot].in_use = 1;
    g_fds[slot].fd_num = fd_num;
    g_fds[slot].flags = flags & (OPEN_ACCMODE | OPEN_APPEND | OPEN_NONBLOCK);
    g_fds[slot].owner = usercmd_current_pid();
    g_fds[slot].shm = id + 1;
    unsigned int length = strlen(path);
    if (length >= sizeof(g_fds[slot].path)) length = sizeof(g_fds[slot].path) - 1u;
    memcpy(g_fds[slot].path, path, length);
    return fd_num;
}

/* write(2) on a shared memory object: it grows to hold the data. */
static int syscall_shm_write(fd_table_t* f, const void* buffer, unsigned int count) {
    if ((f->flags & OPEN_ACCMODE) == OPEN_RDONLY) return -EBADF;
    int id = f->shm - 1;
    if (f->flags & OPEN_APPEND) f->cursor = shm_size(id);
    if (count > 0xFFFFFFFFu - f->cursor) return -EFBIG;
    if (f->cursor + count > shm_size(id)) {
        int r = shm_truncate(id, f->cursor + count);
        if (r < 0) return r;
    }
    int wrote = shm_write(id, f->cursor, buffer, count);
    if (wrote > 0) f->cursor += (unsigned int)wrote;
    return wrote;
}

/* mmap(2): anonymous memory (private, or shared with forked children) and
 * shared memory objects. Other descriptors give -ENODEV; the C library
 * reads files into private mappings itself. Returns the address or -errno. */
static int syscall_mmap(unsigned int addr, unsigned int length, int prot, int flags,
                        int fd, unsigned int offset) {
    int type = flags & 3;
    int writable = (prot & MMAP_PROT_WRITE) != 0;
    if (!length || (type != MMAP_SHARED && type != MMAP_PRIVATE)) return -EINVAL;
    if (flags & MMAP_ANONYMOUS) {
        if (type == MMAP_PRIVATE) {
            unsigned int r = usercmd_mmap(addr, length, prot, flags);
            return r == (unsigned int)-1 ? -ENOMEM : (int)r;
        }
        if (length > SHM_SIZE_MAX) return -ENOMEM;
        int id;
        int r = shm_create_anonymous(length, &id);
        if (r < 0) return r;
        r = usercmd_mmap_shared(addr, length, flags, id, 0, writable);
        shm_unref(id);   /* the mapping keeps it alive */
        return r;
    }
    if (offset & 4095u) return -EINVAL;
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot < 0) return -EBADF;
    fd_table_t* f = &g_fds[slot];
    if (f->device == FD_DEVICE_ZERO)   /* the traditional way to ask for anonymous memory */
        return syscall_mmap(addr, length, prot, flags | MMAP_ANONYMOUS, -1, 0);
    if (!f->shm) return -ENODEV;
    unsigned int access = f->flags & OPEN_ACCMODE;
    if (access == OPEN_WRONLY) return -EACCES;
    int id = f->shm - 1;
    if (type == MMAP_SHARED) {
        if (writable && access != OPEN_RDWR) return -EACCES;
        return usercmd_mmap_shared(addr, length, flags, id, offset, writable);
    }
    unsigned int size = shm_size(id);
    if (offset > size || length > size - offset) return -ENXIO;
    unsigned int r = usercmd_mmap(addr, length, prot, flags);   /* a private copy */
    if (r == (unsigned int)-1) return -ENOMEM;
    (void)shm_read(id, offset, (void*)r, length);
    return (int)r;
}

/* ---- AF_UNIX descriptors (unixsock.c) ----
 * Descriptors sent over a socket travel as "in-flight" slots of the
 * descriptor table: a copy of the sender's slot that no process owns, until
 * the receiver gets it or the message is destroyed. */
#define SOCK_MSG_PEEK     0x02u
#define SOCK_MSG_CTRUNC   0x08u
#define SOCK_MSG_TRUNC    0x20u
#define SOCK_MSG_DONTWAIT 0x40u
#define SOCK_SOL_SOCKET   1
#define SOCK_SCM_RIGHTS   1
#define SOCK_MAX_IOV      64
#define SOCK_MSG_BUFFER_MAX 0x40000u   /* sendmsg/recvmsg on TCP/UDP gather through the kernel heap */

void syscall_release_inflight(int handle) {
    if (handle >= 0 && handle < MAX_FDS && g_fds[handle].in_use && g_fds[handle].owner == INFLIGHT_OWNER)
        syscall_close_fd_slot(handle);
}

static int syscall_make_inflight(int fd) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot < 0) return -EBADF;
    int copy = syscall_alloc_fd_slot();
    if (copy < 0) return -ENFILE;
    g_fds[copy] = g_fds[slot];
    g_fds[copy].owner = INFLIGHT_OWNER;
    g_fds[copy].fd_num = -1;
    syscall_fd_add_ref(copy);
    return copy;
}

/* Gives an in-flight descriptor to the current process: its number, or -1
 * (it is closed) when the process has no free number. */
static int syscall_receive_inflight(int handle) {
    unsigned int owner = usercmd_current_pid();
    int fd = syscall_alloc_fd_num(owner);
    if (fd < 0) {
        syscall_release_inflight(handle);
        return -1;
    }
    g_fds[handle].owner = owner;
    g_fds[handle].fd_num = fd;
    return fd;
}

static int syscall_fd_unix(int fd, int* nonblock) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot < 0) return -EBADF;
    if (!g_fds[slot].unix_sock) return -ENOTSOCK;
    if (nonblock) *nonblock = (g_fds[slot].flags & OPEN_NONBLOCK) != 0;
    return g_fds[slot].unix_sock - 1;
}

/* Creates a descriptor for AF_UNIX socket `id`; drops the socket on failure. */
static int syscall_install_unix(int id, int nonblock) {
    unsigned int owner = usercmd_current_pid();
    int slot = syscall_alloc_fd_slot();
    int fd = syscall_alloc_fd_num(owner);
    if (slot < 0 || fd < 0) {
        unix_unref(id);
        return slot < 0 ? -ENFILE : -EMFILE;
    }
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
    g_fds[slot].in_use = 1;
    g_fds[slot].owner = owner;
    g_fds[slot].fd_num = fd;
    g_fds[slot].flags = OPEN_RDWR | (nonblock ? OPEN_NONBLOCK : 0);
    g_fds[slot].unix_sock = id + 1;
    return fd;
}

/* struct sockaddr_un: u16 family (1), then a path, or for the abstract
 * namespace a 0 byte and a name of addrlen - 3 bytes. */
static int syscall_read_sockaddr_un(const registers_t* regs, unsigned int addr, unsigned int len,
                                    unix_addr_t* out) {
    if (!addr) return -EFAULT;
    if (len < 3u) return -EINVAL;
    if (len > 2u + 108u) len = 2u + 108u;
    if (!syscall_user_range_valid(regs, addr, len)) return -EFAULT;
    const unsigned char* a = (const unsigned char*)addr;
    if ((a[0] | (a[1] << 8)) != 1) return -EAFNOSUPPORT;
    const unsigned char* name = a + 2;
    unsigned int n = len - 2u;
    memset(out, 0, sizeof(*out));
    if (name[0] == 0) {
        out->len = n;
        memcpy(out->bytes, name, n);
        return 0;
    }
    char path[109];
    unsigned int k = 0;
    while (k < n && name[k]) {
        path[k] = (char)name[k];
        k++;
    }
    path[k] = 0;
    char absolute[128];
    if (syscall_absolute_path(path, absolute) != 0) return -ENOENT;
    unsigned int length = strlen(absolute);
    if (length >= UNIX_ADDR_MAX) return -ENAMETOOLONG;
    memcpy(out->bytes, absolute, length);
    out->len = length;
    return 0;
}

static int syscall_write_sockaddr_un(const registers_t* regs, unsigned int addr, unsigned int lenptr,
                                     const unix_addr_t* name) {
    if (!addr) return 0;
    if (!lenptr || !syscall_user_range_valid(regs, lenptr, 4u)) return -EFAULT;
    unsigned char sa[2u + UNIX_ADDR_MAX + 1u];
    memset(sa, 0, sizeof(sa));
    sa[0] = 1;
    unsigned int full = 2u;
    if (name && name->len) {
        memcpy(sa + 2, name->bytes, name->len);
        full = 2u + name->len + (name->bytes[0] ? 1u : 0u);   /* paths end with a 0 byte */
    }
    unsigned int n = *(unsigned int*)lenptr < full ? *(unsigned int*)lenptr : full;
    if (n && !syscall_user_range_valid(regs, addr, n)) return -EFAULT;
    memcpy((void*)addr, sa, n);
    *(unsigned int*)lenptr = full;
    return 0;
}

static int syscall_unix_unlink(const char* absolute_path) {
    unix_addr_t name;
    unsigned int length = strlen(absolute_path);
    if (!length || length >= UNIX_ADDR_MAX) return -ENOENT;
    name.len = length;
    memcpy(name.bytes, absolute_path, length);
    return unix_unlink_name(&name);
}

/* unix_recv, giving received descriptors to the caller when `fds` has room
 * (count in *nfds) and closing the others. *ctrunc reports a loss. */
static int syscall_unix_recv(int id, const unix_iov_t* iov, int iovcnt, int flags, int nonblock,
                             int* fds, int fds_room, unix_addr_t* from, int* msg_flags) {
    int handles[UNIX_MAX_FDS];
    int count = 0, mflags = 0;
    int r = unix_recv(id, iov, iovcnt, flags, nonblock, handles, &count, from, &mflags);
    int kept = 0;
    for (int i = 0; i < count; i++) {
        if (fds && kept < fds_room) {
            int fd = syscall_receive_inflight(handles[i]);
            if (fd >= 0) {
                fds[kept++] = fd;
                continue;
            }
        } else {
            syscall_release_inflight(handles[i]);
        }
        mflags |= SOCK_MSG_CTRUNC;
    }
    if (fds) fds[UNIX_MAX_FDS] = kept;   /* the count rides after the array */
    if (msg_flags) *msg_flags = mflags;
    return r;
}

/* struct msghdr (i386): name, namelen, iov, iovlen, control, controllen, flags. */
typedef struct {
    unsigned int name, namelen, iov, iovlen, control, controllen, flags;
} user_msghdr_t;

static int syscall_read_iov(const registers_t* regs, const user_msghdr_t* m, unix_iov_t* iov,
                            unsigned int* total_out) {
    if (m->iovlen > SOCK_MAX_IOV) return -EMSGSIZE;
    if (m->iovlen && !syscall_user_range_valid(regs, m->iov, m->iovlen * 8u)) return -EFAULT;
    unsigned int total = 0;
    for (unsigned int i = 0; i < m->iovlen; i++) {
        const unsigned int* v = (const unsigned int*)(m->iov + i * 8u);
        iov[i].base = (void*)v[0];
        iov[i].len = v[1];
        if (iov[i].len > SYS_FILE_IO_LIMIT - total) return -EMSGSIZE;
        if (iov[i].len && !syscall_user_range_valid(regs, v[0], v[1])) return -EFAULT;
        total += iov[i].len;
    }
    *total_out = total;
    return 0;
}

/* sendmsg/recvmsg on a TCP or UDP socket: gathered through a kernel buffer,
 * without control data. */
static int syscall_inet_msg(registers_t* regs, int id, int nonblock, unsigned int msgp, int sending,
                            unsigned int flags) {
    user_msghdr_t m;
    memcpy(&m, (const void*)msgp, sizeof(m));
    unix_iov_t iov[SOCK_MAX_IOV];
    unsigned int total;
    int r = syscall_read_iov(regs, &m, iov, &total);
    if (r) return r;
    if (sending && m.control && m.controllen) return -EOPNOTSUPP;
    if (total > SOCK_MSG_BUFFER_MAX) total = SOCK_MSG_BUFFER_MAX;
    unsigned char* buffer = (unsigned char*)kmalloc(total ? total : 1u);
    if (!buffer) return -ENOMEM;
    unsigned int ip = 0;
    unsigned short port = 0;
    if (sending) {
        unsigned int done = 0;
        for (unsigned int i = 0; i < m.iovlen && done < total; i++) {
            unsigned int n = iov[i].len < total - done ? iov[i].len : total - done;
            memcpy(buffer + done, iov[i].base, n);
            done += n;
        }
        int has_dst = m.name && m.namelen;
        r = has_dst ? syscall_read_sockaddr(regs, m.name, m.namelen, &ip, &port) : 0;
        if (r == 0) r = sock_send(id, buffer, total, nonblock, has_dst, ip, port);
    } else {
        r = sock_recv(id, buffer, total, nonblock, (flags & SOCK_MSG_PEEK) != 0, &ip, &port);
        unsigned int done = 0;
        for (unsigned int i = 0; r > 0 && i < m.iovlen && done < (unsigned int)r; i++) {
            unsigned int n = iov[i].len < (unsigned int)r - done ? iov[i].len : (unsigned int)r - done;
            memcpy(iov[i].base, buffer + done, n);
            done += n;
        }
        if (r >= 0) {
            (void)syscall_write_sockaddr(regs, m.name, msgp + 4u, ip, port);
            ((user_msghdr_t*)msgp)->controllen = 0;
            ((user_msghdr_t*)msgp)->flags = 0;
        }
    }
    free(buffer);
    return r;
}

static int syscall_unix_sendmsg(registers_t* regs, int id, int nonblock, unsigned int msgp) {
    user_msghdr_t m;
    memcpy(&m, (const void*)msgp, sizeof(m));
    unix_iov_t iov[SOCK_MAX_IOV];
    unsigned int total;
    int r = syscall_read_iov(regs, &m, iov, &total);
    if (r) return r;
    unix_addr_t dest;
    int has_dest = m.name && m.namelen;
    if (has_dest && (r = syscall_read_sockaddr_un(regs, m.name, m.namelen, &dest)) != 0) return r;
    int handles[UNIX_MAX_FDS];
    int count = 0;
    if (m.control && m.controllen) {
        if (!syscall_user_range_valid(regs, m.control, m.controllen)) return -EFAULT;
        unsigned int pos = 0;
        while (r == 0 && pos + 12u <= m.controllen) {
            const unsigned int* c = (const unsigned int*)(m.control + pos);
            if (c[0] < 12u || c[0] > m.controllen - pos) {
                r = -EINVAL;
                break;
            }
            if (c[1] == SOCK_SOL_SOCKET && c[2] == SOCK_SCM_RIGHTS) {
                for (unsigned int k = 0; k < (c[0] - 12u) / 4u; k++) {
                    if (count == UNIX_MAX_FDS) {
                        r = -EINVAL;
                        break;
                    }
                    int h = syscall_make_inflight((int)c[3 + k]);
                    if (h < 0) {
                        r = h;
                        break;
                    }
                    handles[count++] = h;
                }
            }
            pos += (c[0] + 3u) & ~3u;
        }
    }
    if (r == 0) {
        r = unix_send(id, iov, (int)m.iovlen, handles, count, has_dest ? &dest : (unix_addr_t*)0, nonblock);
        if (r > 0 || (r == 0 && unix_type(id) != UNIX_SOCK_STREAM)) count = 0;   /* the message has them */
    }
    for (int i = 0; i < count; i++) syscall_release_inflight(handles[i]);
    return r;
}

static int syscall_unix_recvmsg(registers_t* regs, int id, int nonblock, unsigned int msgp,
                                unsigned int flags) {
    user_msghdr_t m;
    memcpy(&m, (const void*)msgp, sizeof(m));
    unix_iov_t iov[SOCK_MAX_IOV];
    unsigned int total;
    int r = syscall_read_iov(regs, &m, iov, &total);
    if (r) return r;
    unsigned int room = 0;
    if (m.control && m.controllen) {
        if (!syscall_user_range_valid(regs, m.control, m.controllen)) return -EFAULT;
        if (m.controllen >= 16u) room = (m.controllen - 12u) / 4u;
        if (room > UNIX_MAX_FDS) room = UNIX_MAX_FDS;
    }
    int fds[UNIX_MAX_FDS + 1];
    unix_addr_t from;
    int mflags = 0;
    r = syscall_unix_recv(id, iov, (int)m.iovlen,
                          ((flags & SOCK_MSG_PEEK) ? UNIX_RECV_PEEK : 0) |
                          ((flags & SOCK_MSG_TRUNC) ? UNIX_RECV_TRUNC : 0),
                          nonblock, fds, (int)room, &from, &mflags);
    if (r < 0) return r;
    user_msghdr_t* out = (user_msghdr_t*)msgp;
    int kept = fds[UNIX_MAX_FDS];
    if (kept) {
        unsigned int* c = (unsigned int*)m.control;
        c[0] = 12u + (unsigned int)kept * 4u;
        c[1] = SOCK_SOL_SOCKET;
        c[2] = SOCK_SCM_RIGHTS;
        for (int i = 0; i < kept; i++) c[3 + i] = (unsigned int)fds[i];
        out->controllen = c[0];
    } else {
        out->controllen = 0;
    }
    if (m.name) (void)syscall_write_sockaddr_un(regs, m.name, msgp + 4u, &from);
    out->flags = (unsigned int)mflags;
    return r;
}

/* Socket calls on AF_UNIX descriptors and the calls that may create them.
 * Returns 1 with *result set when it handled the call. */
static int syscall_unix_call(registers_t* regs, unsigned int num, unsigned int arg1,
                             unsigned int arg2, unsigned int arg3, int* result) {
    int nonblock = 0, r;
    int id;
    switch (num) {
        case SYS_SOCKET:
            if (arg1 != 1u) return 0;
            r = unix_create((int)(arg2 & 0xFFu), &id);
            *result = r < 0 ? r : syscall_install_unix(id, (arg2 & 0x800u) != 0);
            return 1;
        case SYS_SOCKETPAIR: {
            int a, b;
            if (arg1 != 1u) {
                *result = -EOPNOTSUPP;
                return 1;
            }
            r = unix_pair((int)(arg2 & 0xFFu), &a, &b);
            if (r < 0) {
                *result = r;
                return 1;
            }
            int fa = syscall_install_unix(a, (arg2 & 0x800u) != 0);
            if (fa < 0) {
                unix_unref(b);
                *result = fa;
                return 1;
            }
            int fb = syscall_install_unix(b, (arg2 & 0x800u) != 0);
            if (fb < 0) {
                int slot = syscall_find_fd_slot(usercmd_current_pid(), fa);
                if (slot >= 0) syscall_close_fd_slot(slot);
                *result = fb;
                return 1;
            }
            ((int*)regs->esi)[0] = fa;
            ((int*)regs->esi)[1] = fb;
            *result = 0;
            return 1;
        }
        case SYS_SENDMSG:
        case SYS_RECVMSG:
            id = syscall_fd_unix((int)arg1, &nonblock);
            if (arg3 & SOCK_MSG_DONTWAIT) nonblock = 1;
            if (id == -ENOTSOCK) {
                id = syscall_fd_socket((int)arg1, &nonblock);
                if (arg3 & SOCK_MSG_DONTWAIT) nonblock = 1;
                *result = id < 0 ? id : syscall_inet_msg(regs, id, nonblock, arg2, num == SYS_SENDMSG, arg3);
            } else if (id < 0) {
                *result = id;
            } else {
                *result = num == SYS_SENDMSG ? syscall_unix_sendmsg(regs, id, nonblock, arg2)
                                             : syscall_unix_recvmsg(regs, id, nonblock, arg2, arg3);
            }
            return 1;
        case SYS_BIND: case SYS_CONNECT: case SYS_LISTEN: case SYS_ACCEPT: case SYS_SHUTDOWN:
        case SYS_GETSOCKNAME: case SYS_GETPEERNAME:
            id = syscall_fd_unix((int)arg1, &nonblock);
            break;
        case SYS_SENDTO: case SYS_RECVFROM: case SYS_SETSOCKOPT: case SYS_GETSOCKOPT:
            if (!syscall_user_range_valid(regs, arg1, num == SYS_SENDTO || num == SYS_RECVFROM ? 24u : 20u))
                return 0;   /* the other path reports it */
            id = syscall_fd_unix(*(const int*)arg1, &nonblock);
            break;
        default:
            return 0;
    }
    if (id == -ENOTSOCK || id == -EBADF) return 0;   /* not ours: TCP/UDP or no descriptor */
    unix_addr_t name;
    switch (num) {
        case SYS_BIND:
        case SYS_CONNECT:
            r = syscall_read_sockaddr_un(regs, arg2, arg3, &name);
            if (r == 0) r = num == SYS_BIND ? unix_bind(id, &name) : unix_connect(id, &name, nonblock);
            break;
        case SYS_LISTEN:
            r = unix_listen(id, (int)arg2);
            break;
        case SYS_ACCEPT: {
            int child;
            if (arg2 && (!arg3 || !syscall_user_range_valid(regs, arg3, 4u))) {
                r = -EFAULT;
                break;
            }
            r = unix_accept(id, nonblock, &child);
            if (r < 0) break;
            r = syscall_install_unix(child, 0);
            if (r >= 0 && arg2 && unix_name(child, 1, &name) == 0)
                (void)syscall_write_sockaddr_un(regs, arg2, arg3, &name);
            break;
        }
        case SYS_SHUTDOWN:
            r = unix_shutdown(id, (int)arg2);
            break;
        case SYS_GETSOCKNAME:
        case SYS_GETPEERNAME:
            if (!arg2) {
                r = -EFAULT;
                break;
            }
            r = unix_name(id, num == SYS_GETPEERNAME, &name);
            if (r == 0) r = syscall_write_sockaddr_un(regs, arg2, arg3, &name);
            break;
        case SYS_SENDTO:
        case SYS_RECVFROM: {
            unsigned int v[6];
            memcpy(v, (const void*)arg1, sizeof(v));
            if (v[3] & SOCK_MSG_DONTWAIT) nonblock = 1;
            if (v[2] > SYS_FILE_IO_LIMIT || (v[2] && !syscall_user_range_valid(regs, v[1], v[2]))) {
                r = -EFAULT;
                break;
            }
            unix_iov_t iov = { (void*)v[1], v[2] };
            if (num == SYS_SENDTO) {
                int has_dest = v[4] != 0;
                r = has_dest ? syscall_read_sockaddr_un(regs, v[4], v[5], &name) : 0;
                if (r == 0) r = unix_send(id, &iov, 1, 0, 0, has_dest ? &name : (unix_addr_t*)0, nonblock);
            } else {
                if (v[4] && (!v[5] || !syscall_user_range_valid(regs, v[5], 4u))) {
                    r = -EFAULT;
                    break;
                }
                r = syscall_unix_recv(id, &iov, 1,
                                      ((v[3] & SOCK_MSG_PEEK) ? UNIX_RECV_PEEK : 0) |
                                      ((v[3] & SOCK_MSG_TRUNC) ? UNIX_RECV_TRUNC : 0),
                                      nonblock, (int*)0, 0, &name, (int*)0);
                if (r >= 0) (void)syscall_write_sockaddr_un(regs, v[4], v[5], &name);
            }
            break;
        }
        case SYS_SETSOCKOPT:
        case SYS_GETSOCKOPT: {
            /* args: fd, level, name, value, len (set) / len* (get) */
            if (!syscall_user_range_valid(regs, arg1, 20u)) {
                r = -EFAULT;
                break;
            }
            unsigned int v[5];
            memcpy(v, (const void*)arg1, sizeof(v));
            if (v[1] != SOCK_SOL_SOCKET) {
                r = -ENOPROTOOPT;
                break;
            }
            if (num == SYS_SETSOCKOPT) {
                /* Buffer sizes are fixed; credentials are always available. */
                r = (v[2] == 2 || v[2] == 7 || v[2] == 8 || v[2] == 16) ? 0 : -ENOPROTOOPT;
                break;
            }
            unsigned int value[3] = { 0, 0, 0 };
            unsigned int len = 4u;
            if (v[2] == 3) value[0] = (unsigned int)unix_type(id);            /* SO_TYPE */
            else if (v[2] == 4) value[0] = 0;                                  /* SO_ERROR */
            else if (v[2] == 30) value[0] = (unsigned int)unix_is_listening(id); /* SO_ACCEPTCONN */
            else if (v[2] == 7 || v[2] == 8) value[0] = UNIX_QUEUE_SIZE;       /* SO_SNDBUF, SO_RCVBUF */
            else if (v[2] == 16) value[0] = 1;                                 /* SO_PASSCRED */
            else if (v[2] == 17) {                                             /* SO_PEERCRED */
                unix_cred_t cred;
                r = unix_peer_cred(id, &cred);
                if (r) break;
                value[0] = cred.pid;
                value[1] = cred.uid;
                value[2] = cred.gid;
                len = 12u;
            } else {
                r = -ENOPROTOOPT;
                break;
            }
            if (!v[4] || !syscall_user_range_valid(regs, v[4], 4u)) {
                r = -EFAULT;
                break;
            }
            unsigned int n = *(unsigned int*)v[4] < len ? *(unsigned int*)v[4] : len;
            if (n && !syscall_user_range_valid(regs, v[3], n)) {
                r = -EFAULT;
                break;
            }
            memcpy((void*)v[3], value, n);
            *(unsigned int*)v[4] = len;
            r = 0;
            break;
        }
        default:
            r = -ENOSYS;
            break;
    }
    *result = r;
    return 1;
}

/* poll(2) readiness for any descriptor. */
static int syscall_fd_poll(int fd) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot >= 0) {
        fd_table_t* f = &g_fds[slot];
        if (f->sock) return sock_poll_events(f->sock - 1);
        if (f->unix_sock) return unix_poll(f->unix_sock - 1);
        if (f->pty) return pty_poll(f->pty - 1, f->pty_master);
        if (f->device == FD_DEVICE_INPUT) return input_poll(f->cursor);
        if (f->pipe) {
            pipe_buf_t* p = f->pipe;
            if (f->pipe_write) {
                if (p->readers <= 0) return NET_POLLERR;
                return p->count < PIPE_BUF_SIZE ? NET_POLLOUT : 0;
            }
            int ev = p->count ? NET_POLLIN : 0;
            if (p->writers <= 0) ev |= NET_POLLHUP;
            return ev;
        }
        return NET_POLLIN | NET_POLLOUT; /* regular files never block */
    }
    if (fd == FD_STDIN) {
        if (g_pipe_active && pipe_has_input()) return NET_POLLIN;
        if (g_terminal && g_terminal->poll_in) return g_terminal->poll_in() ? NET_POLLIN : 0;
        return has_key() > 0 ? NET_POLLIN : 0; /* negative: no keyboard driver */
    }
    if (fd == FD_STDOUT || fd == FD_STDERR) return NET_POLLOUT;
    return NET_POLLNVAL;
}

static void syscall_socket_call(registers_t* regs, unsigned int num,
                                unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    int r = 0;
    if (syscall_unix_call(regs, num, arg1, arg2, arg3, &r)) {
        regs->eax = (unsigned int)r;
        return;
    }
    switch (num) {
        case SYS_SOCKET: {
            int nonblock = (arg2 & 0x800u) != 0;          /* SOCK_NONBLOCK */
            int id = sock_create((int)arg1, (int)(arg2 & 0xFFu), (int)arg3);
            r = id < 0 ? id : syscall_install_socket(id, nonblock);
            break;
        }
        case SYS_BIND:
        case SYS_CONNECT: {
            int nonblock = 0;
            unsigned int ip = 0;
            unsigned short port = 0;
            int id = syscall_fd_socket((int)arg1, &nonblock);
            if (id < 0) { r = id; break; }
            r = syscall_read_sockaddr(regs, arg2, arg3, &ip, &port);
            if (r != 0) break;
            r = num == SYS_BIND ? sock_bind(id, ip, port) : sock_connect(id, ip, port, nonblock);
            break;
        }
        case SYS_LISTEN: {
            int id = syscall_fd_socket((int)arg1, 0);
            r = id < 0 ? id : sock_listen(id, (int)arg2);
            break;
        }
        case SYS_ACCEPT: {
            int nonblock = 0;
            unsigned int ip = 0;
            unsigned short port = 0;
            int id = syscall_fd_socket((int)arg1, &nonblock);
            if (id < 0) { r = id; break; }
            if (arg2 && (!arg3 || !syscall_user_range_valid(regs, arg3, 4u))) { r = -NET_EFAULT; break; }
            int child = sock_accept(id, &ip, &port, nonblock);
            if (child < 0) { r = child; break; }
            r = syscall_install_socket(child, 0);
            if (r >= 0) (void)syscall_write_sockaddr(regs, arg2, arg3, ip, port);
            break;
        }
        case SYS_SENDTO:
        case SYS_RECVFROM: {
            /* args: fd, buf, len, flags, addr, addrlen (sendto) / addrlen* (recvfrom) */
            if (!syscall_user_range_valid(regs, arg1, 24u)) { r = -NET_EFAULT; break; }
            unsigned int v[6];
            memcpy(v, (const void*)arg1, sizeof(v));
            int nonblock = 0;
            int id = syscall_fd_socket((int)v[0], &nonblock);
            if (id < 0) { r = id; break; }
            if (v[2] > SYS_FILE_IO_LIMIT || (v[2] && !syscall_user_range_valid(regs, v[1], v[2]))) {
                r = -NET_EFAULT;
                break;
            }
            if (v[3] & MSG_DONTWAIT_FLAG) nonblock = 1;
            unsigned int ip = 0;
            unsigned short port = 0;
            if (num == SYS_SENDTO) {
                int has_dst = v[4] != 0;
                if (has_dst) {
                    r = syscall_read_sockaddr(regs, v[4], v[5], &ip, &port);
                    if (r != 0) break;
                }
                r = sock_send(id, (const void*)v[1], v[2], nonblock, has_dst, ip, port);
            } else {
                if (v[4] && (!v[5] || !syscall_user_range_valid(regs, v[5], 4u))) { r = -NET_EFAULT; break; }
                r = sock_recv(id, (void*)v[1], v[2], nonblock, (v[3] & MSG_PEEK_FLAG) != 0, &ip, &port);
                if (r >= 0) (void)syscall_write_sockaddr(regs, v[4], v[5], ip, port);
            }
            break;
        }
        case SYS_SHUTDOWN: {
            int id = syscall_fd_socket((int)arg1, 0);
            r = id < 0 ? id : sock_shutdown(id, (int)arg2);
            break;
        }
        case SYS_SETSOCKOPT:
        case SYS_GETSOCKOPT: {
            /* args: fd, level, name, value, len (set) / len* (get) */
            if (!syscall_user_range_valid(regs, arg1, 20u)) { r = -NET_EFAULT; break; }
            unsigned int v[5];
            memcpy(v, (const void*)arg1, sizeof(v));
            int id = syscall_fd_socket((int)v[0], 0);
            if (id < 0) { r = id; break; }
            unsigned char value[64];
            if (num == SYS_SETSOCKOPT) {
                unsigned int len = v[4] > sizeof(value) ? sizeof(value) : v[4];
                if (len && !syscall_user_range_valid(regs, v[3], len)) { r = -NET_EFAULT; break; }
                memset(value, 0, sizeof(value));
                if (len) memcpy(value, (const void*)v[3], len);
                r = sock_setopt(id, (int)v[1], (int)v[2], value, len);
            } else {
                if (!v[4] || !syscall_user_range_valid(regs, v[4], 4u)) { r = -NET_EFAULT; break; }
                unsigned int user_len = *(unsigned int*)v[4];
                unsigned int len = sizeof(value);
                r = sock_getopt(id, (int)v[1], (int)v[2], value, &len);
                if (r != 0) break;
                unsigned int n = user_len < len ? user_len : len;
                if (n && !syscall_user_range_valid(regs, v[3], n)) { r = -NET_EFAULT; break; }
                memcpy((void*)v[3], value, n);
                *(unsigned int*)v[4] = len;
            }
            break;
        }
        case SYS_GETSOCKNAME:
        case SYS_GETPEERNAME: {
            unsigned int ip = 0;
            unsigned short port = 0;
            int id = syscall_fd_socket((int)arg1, 0);
            if (id < 0) { r = id; break; }
            if (!arg2) { r = -NET_EFAULT; break; }
            r = sock_getname(id, num == SYS_GETPEERNAME, &ip, &port);
            if (r == 0) r = syscall_write_sockaddr(regs, arg2, arg3, ip, port);
            break;
        }
        case SYS_POLL: {
            /* struct pollfd { int fd; short events; short revents; } */
            unsigned int nfds = arg2;
            int timeout = (int)arg3;
            if (nfds > 64u) { r = -NET_EINVAL; break; }
            if (nfds && !syscall_user_range_valid(regs, arg1, nfds * 8u)) { r = -NET_EFAULT; break; }
            unsigned char* pfd = (unsigned char*)arg1;
            unsigned int start = idt_get_millis();
            for (;;) {
                net_poll();
                r = 0;
                for (unsigned int i = 0; i < nfds; i++) {
                    int fd = *(int*)(pfd + i * 8u);
                    unsigned short events = *(unsigned short*)(pfd + i * 8u + 4u);
                    unsigned short rev = 0;
                    if (fd >= 0) {
                        rev = (unsigned short)(syscall_fd_poll(fd) &
                              (events | NET_POLLERR | NET_POLLHUP | NET_POLLNVAL));
                    }
                    *(unsigned short*)(pfd + i * 8u + 6u) = rev;
                    if (rev) r++;
                }
                if (r || timeout == 0) break;
                if (timeout > 0 && idt_get_millis() - start >= (unsigned int)timeout) break;
                if (usercmd_wait_interrupted()) { r = -EINTR; break; }
                asm volatile("sti" ::: "memory");
                sched_sleep_ms(1u);
                asm volatile("cli" ::: "memory");
            }
            break;
        }
        case SYS_NET_RESOLVE: {
            unsigned int ip = 0;
            if (!syscall_user_string_valid(regs, (const char*)arg1, 256u) ||
                !syscall_user_range_valid(regs, arg2, 4u)) { r = -NET_EFAULT; break; }
            r = net_resolve((const char*)arg1, &ip);
            if (r == 0) {
                unsigned char* out = (unsigned char*)arg2;
                out[0] = (unsigned char)(ip >> 24);
                out[1] = (unsigned char)(ip >> 16);
                out[2] = (unsigned char)(ip >> 8);
                out[3] = (unsigned char)ip;
            }
            break;
        }
        default:
            r = -38; /* ENOSYS */
            break;
    }
    regs->eax = (unsigned int)r;
}

static void syscall_dispatch(registers_t* regs) {
    unsigned int syscall_num = regs->eax;
    unsigned int arg1 = regs->ebx;
    unsigned int arg2 = regs->ecx;
    unsigned int arg3 = regs->edx;
    unsigned int arg4 = regs->esi;
    (void)arg4;

    if (input_take_restore_request()) {
        /* Ctrl+Alt+Backspace was pressed while input was grabbed. */
        syscall_restore_console();
        syscall_flush_deferred_console();
    }

    if (!syscall_validate_user_arguments(regs, syscall_num, arg1, arg2, arg3, arg4)) {
        regs->eax = (unsigned int)-1;
        return;
    }

    switch (syscall_num) {   /* the screen belongs to the display server */
        case SYS_GFX_MODE: case SYS_GFX_PUTPIXEL: case SYS_GFX_RECT: case SYS_GFX_CLEAR:
        case SYS_GFX_BITMAP: case SYS_GFX_PALETTE: case SYS_GFX_FRAMEBUF:
            if ((syscall_num != SYS_GFX_MODE || (int)arg1 != -1) && syscall_display_busy()) {
                regs->eax = (unsigned int)-EBUSY;
                return;
            }
            break;
        default:
            break;
    }

    switch (syscall_num) {
        case SYS_PRINT_CHAR:
            print_char((char)arg1);
            regs->eax = 0;
            break;

        case SYS_PRINT_STRING: {
            const char* string = (const char*)arg1;
            unsigned int length = 0;
            if (!syscall_user_string_valid(regs, string, 4096)) {
                regs->eax = (unsigned int)-1;
                break;
            }
            while (length < 4096 && string[length]) length++;
            if (length == 4096) {
                regs->eax = (unsigned int)-1;
                break;
            }
            for (unsigned int i = 0; i < length; i++) print_char(string[i]);
            regs->eax = length;
            break;
        }

        case SYS_CLEAR_SCREEN:
            clear_screen();
            regs->eax = 0;
            break;

        case SYS_TEXT_WRITE_CELL: {
            unsigned int col = arg1 & 0xFFFFu;
            unsigned int row = arg1 >> 16;
            if (col < VGA_WIDTH && row < VGA_HEIGHT) {
                console_put_cell((int)col, (int)row, (unsigned char)arg2, (unsigned char)(arg2 >> 8));
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_VFS_READ_FILE:
        case SYS_VFS_WRITE_FILE: {
            char absolute_path[128];
            int is_write = syscall_num == SYS_VFS_WRITE_FILE;
            unsigned int limit = arg3;
            int result = -1;
            if (limit <= SYS_FILE_IO_LIMIT &&
                syscall_user_string_valid(regs, (const char*)arg1, 128) &&
                (!limit || syscall_user_range_valid(regs, arg2, limit)) &&
                syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                (!is_write || permissions_check(absolute_path, CYK_PERMISSION_WRITE) == 0)) {
                result = is_write
                    ? vfs_write_file(absolute_path, (const void*)arg2, limit)
                    : vfs_read_file_by_name(absolute_path, (void*)arg2, limit);
            }
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_EXIT: {
            // arg1 = exit code
            regs->eax = arg1;
            if (sched_current_is_thread()) syscall_exit_current_task((int)(arg1 & 0xFFu) | 0x100);
            if (sched_current_pid() > 1u) syscall_exit_current_task((int)arg1);
            if (usercmd_is_running()) {
                usercmd_terminate((int)arg1);
            }
            break;
        }

        case SYS_THREAD_CREATE: {
            /* The thread enters user mode at arg1 with stack arg2 and TLS
             * (the %gs base) arg3; everything else is this caller's state. */
            registers_t thread_regs = *regs;
            thread_regs.eip = arg1;
            thread_regs.useresp = arg2;
            thread_regs.eax = 0;
            unsigned int pid = usercmd_current_pid();
            int tid = (regs->cs & 3u) && pid > 1u && sched_get_current_vm_space()
                ? sched_spawn_user_thread(&thread_regs, pid, arg3) : -1;
            regs->eax = (unsigned int)(tid > 0 ? tid : -EAGAIN);
            break;
        }

        case SYS_THREAD_EXIT: {
            if (!sched_current_is_thread()) {   /* the first thread: the process ends */
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            if (arg1 && (arg1 & 3u) == 0 && syscall_user_range_valid(regs, arg1, 4u)) {
                *(volatile unsigned int*)arg1 = 0;
                (void)sched_futex_wake((volatile unsigned int*)arg1, 0x7FFFFFFF);
            }
            sched_exit(0);
        }

        case SYS_FUTEX: {
            if ((arg1 & 3u) != 0 || !syscall_user_range_valid(regs, arg1, 4u)) {
                regs->eax = (unsigned int)-EFAULT;
            } else if (arg2 == 0u) {
                regs->eax = (unsigned int)sched_futex_wait((volatile unsigned int*)arg1, arg3, arg4);
            } else if (arg2 == 1u) {
                regs->eax = (unsigned int)sched_futex_wake((volatile unsigned int*)arg1, (int)arg3);
            } else {
                regs->eax = (unsigned int)-ENOSYS;
            }
            break;
        }

        case SYS_SIGACTION: {
            if (arg1 == 0 || arg1 >= 32u || arg1 == 9u || arg1 == 19u) {
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            sched_signal_action_t new_action;
            sched_signal_action_t old_action;
            sched_signal_action_t* new_action_ptr = (sched_signal_action_t*)0;
            syscall_sigaction_t user_action;
            if (arg2) {
                memcpy(&user_action, (const void*)arg2, sizeof(user_action));
                new_action.handler = user_action.handler;
                new_action.mask = user_action.mask;
                new_action.flags = (unsigned int)user_action.flags;
                new_action.restorer = user_action.restorer;
                if (new_action.handler != 0u && new_action.handler != 1u &&
                    (!new_action.restorer ||
                     !syscall_user_range_valid(regs, new_action.handler, 1u) ||
                     !syscall_user_range_valid(regs, new_action.restorer, 1u))) {
                    regs->eax = (unsigned int)-EINVAL;
                    break;
                }
                new_action_ptr = &new_action;
            }
            int result = sched_signal_action((int)arg1, new_action_ptr,
                                             arg3 ? &old_action : (sched_signal_action_t*)0);
            if (result == 0 && arg3) {
                syscall_sigaction_t output = {
                    old_action.handler, old_action.mask, (int)old_action.flags,
                    old_action.restorer
                };
                memcpy((void*)arg3, &output, sizeof(output));
            }
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_SIGPROCMASK: {
            unsigned int set = 0;
            unsigned int old_set = 0;
            if (arg2) memcpy(&set, (const void*)arg2, sizeof(set));
            int result = sched_signal_mask(arg2 ? (int)arg1 : -1, set,
                                           arg3 ? &old_set : (unsigned int*)0);
            if (result == 0 && arg3) memcpy((void*)arg3, &old_set, sizeof(old_set));
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_SIGPENDING: {
            unsigned int pending = sched_signal_pending();
            memcpy((void*)arg1, &pending, sizeof(pending));
            regs->eax = 0;
            break;
        }

        case SYS_SIGSUSPEND: {
            unsigned int mask;
            unsigned int old_mask;
            memcpy(&mask, (const void*)arg1, sizeof(mask));
            regs->eax = (unsigned int)sched_signal_suspend(mask, &old_mask);
            break;
        }

        case SYS_SIGRETURN: {
            int result = syscall_signal_return(regs);
            if (result < 0) regs->eax = (unsigned int)result;
            break;
        }

        case SYS_TKILL:
            if (arg2 == 19u)
                regs->eax = (unsigned int)-ENOSYS;
            else if (arg1 == usercmd_current_pid() &&
                     sched_get_current_vm_space())
                regs->eax = (unsigned int)sched_signal_send(
                    1u, (int)arg2, 1);
            else
                regs->eax = (unsigned int)sched_signal_send(
                    arg1, (int)arg2, 1);
            break;

        case SYS_KILL:
            if (arg2 == 19u)
                regs->eax = (unsigned int)-ENOSYS;
            else if (arg1 == usercmd_current_pid() &&
                     sched_current_pid() <= 1u && sched_get_current_vm_space())
                regs->eax = (unsigned int)sched_signal_send(
                    sched_current_tid(), (int)arg2, 1);
            else
                regs->eax = (unsigned int)sched_signal_send(
                    arg1, (int)arg2, 0);
            break;

        case SYS_GETTID: {
            regs->eax = sched_current_pid() <= 1u &&
                        sched_get_current_vm_space()
                ? usercmd_current_pid() : sched_current_tid();
            break;
        }

        case SYS_FORK: {
            paging_space_t* cur_space = sched_get_current_vm_space();
            if (!cur_space) cur_space = paging_get_active_address_space();
            paging_space_t* child_space = paging_clone_address_space(cur_space);
            if (!child_space) {
                regs->eax = (unsigned int)-1;
                break;
            }
            unsigned int parent_pid = usercmd_current_pid();
            int child_pid = sched_spawn_user_fork("child", child_space, regs, parent_pid);
            if (child_pid < 0) {
                paging_destroy_address_space(child_space);
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_clone_process_fds(parent_pid, (unsigned int)child_pid);
            syscall_copy_cwd(parent_pid, (unsigned int)child_pid);
            usercmd_clone_task_context((unsigned int)child_pid, child_space);
            regs->eax = (unsigned int)child_pid;
            break;
        }

        case SYS_EXECVE: {
            /* Relative to this process's working directory, not the shell's. */
            char exec_path[128];
            if (sched_current_is_thread()) {   /* only a process's first thread may exec */
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            sched_end_group_threads(usercmd_current_pid());
            if (syscall_absolute_path((const char*)arg1, exec_path) != 0 ||
                usercmd_execve(exec_path, (char* const*)arg2,
                               (char* const*)arg3, regs) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_close_cloexec_fds(usercmd_current_pid());
            if (g_display_owner == usercmd_current_pid()) {
                /* The old image and its framebuffer mapping are gone; the
                 * new program keeps the screen and maps it again. */
                g_display_map_space = (void*)0;
                g_display_map_address = 0;
            }
            break;
        }

        case SYS_WAITPID: {
            int status_value = 0;
            int* status_out = (int*)0;
            if (arg2) {
                if (!syscall_user_range_valid(regs, arg2, sizeof(status_value))) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                status_out = &status_value;
            }
            asm volatile("sti" ::: "memory");
            /* Wait in steps so Ctrl+C (or Ctrl+Alt+Backspace) can stop a
             * foreground program that waits for a child. */
            int res;
            for (;;) {
                res = sched_waitpid(usercmd_current_pid(), (int)arg1, status_out, (int)arg3 | 1);
                if (res != 0 || ((int)arg3 & 1)) break;
                if (usercmd_wait_interrupted()) {
                    res = -EINTR;
                    break;
                }
                sched_sleep_ms(5u);
            }
            asm volatile("cli" ::: "memory");
            if (res > 0) usercmd_forget_task_context((unsigned int)res);
            if (res > 0 && arg2) {
                if (!paging_user_range_valid(arg2, sizeof(status_value))) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                *(int*)arg2 = status_value;
            }
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_WAIT: {
            int* status = (int*)arg1;
            regs->eax = (unsigned int)usercmd_wait(status);
            break;
        }

        case SYS_WRITE: {
            // arg1 = fd, arg2 = buffer pointer, arg3 = length
            int fd = (int)arg1;
            const char* buf = (const char*)arg2;
            size_t count = (size_t)arg3;

            if (count > SYS_FILE_IO_LIMIT ||
                (count && !syscall_user_range_valid(regs, arg2, (unsigned int)count))) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (!buf || count == 0) {
                regs->eax = 0;
                break;
            }

            int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (slot >= 0 && g_fds[slot].device) {
                regs->eax = g_fds[slot].device == FD_DEVICE_INPUT ? (unsigned int)-EINVAL
                                                                  : (unsigned int)count;
                break;
            }
            if (slot >= 0 && g_fds[slot].sock) {
                regs->eax = (unsigned int)sock_send(g_fds[slot].sock - 1, buf, (unsigned int)count,
                                                    (g_fds[slot].flags & OPEN_NONBLOCK) != 0, 0, 0, 0);
                break;
            }
            if (slot >= 0 && g_fds[slot].shm) {
                regs->eax = (unsigned int)syscall_shm_write(&g_fds[slot], buf, (unsigned int)count);
                break;
            }
            if (slot >= 0 && g_fds[slot].pty) {
                regs->eax = (unsigned int)pty_write(g_fds[slot].pty - 1, g_fds[slot].pty_master, buf,
                                                    (unsigned int)count, (g_fds[slot].flags & OPEN_NONBLOCK) != 0);
                break;
            }
            if (slot >= 0 && g_fds[slot].unix_sock) {
                unix_iov_t iov = { (void*)buf, (unsigned int)count };
                regs->eax = (unsigned int)unix_send(g_fds[slot].unix_sock - 1, &iov, 1, 0, 0, 0,
                                                    (g_fds[slot].flags & OPEN_NONBLOCK) != 0);
                break;
            }
            if (slot >= 0) {
                if (g_fds[slot].pipe) {
                    if (!g_fds[slot].pipe_write) {
                        regs->eax = (unsigned int)-1;
                        break;
                    }
                    pipe_buf_t* p = g_fds[slot].pipe;
                    int nonblock = (g_fds[slot].flags & OPEN_NONBLOCK) != 0;
                    unsigned int written = 0;
                    asm volatile("sti" ::: "memory");
                    while (written < count) {
                        if (p->readers <= 0) break;
                        while (p->count < PIPE_BUF_SIZE && written < count) {
                            p->data[p->tail] = buf[written++];
                            p->tail = (p->tail + 1u) % PIPE_BUF_SIZE;
                            p->count++;
                        }
                        if (written < count && p->readers > 0) {
                            if (nonblock || usercmd_wait_interrupted()) break;   /* partial write */
                            sched_sleep_ms(2u);
                        }
                    }
                    asm volatile("cli" ::: "memory");
                    if (written > 0) regs->eax = written;
                    else if (p->readers <= 0) regs->eax = (unsigned int)-32;  /* EPIPE */
                    else regs->eax = count ? (unsigned int)-11 : 0;          /* EAGAIN */
                    break;
                }
                if ((g_fds[slot].flags & OPEN_ACCMODE) != 0) {
                    fd_table_t* file = &g_fds[slot];
                if (permissions_check(file->path, CYK_PERMISSION_WRITE) != 0 ||
                    /* Re-resolve: whole-file rewrites (O_TRUNC, other
                     * writers) may have replaced the file's inode. */
                    vfs_find_file(file->path, &file->entry) != 0) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                if (file->flags & OPEN_APPEND) file->cursor = file->entry.size;
                if (vfs_can_write_at(&file->entry)) {
                    /* In-place write: cost proportional to the data written. */
                    if (file->cursor > 0xFFFFFFFFu - arg3) {
                        regs->eax = (unsigned int)-1;
                        break;
                    }
                    int written = vfs_write_at(&file->entry, file->cursor, buf, arg3);
                    if (written > 0) {
                        file->written = 1;
                        file->cursor += (unsigned int)written;
                        if (file->cursor > file->entry.size) file->entry.size = file->cursor;
                    }
                    regs->eax = (unsigned int)(written >= 0 ? written : -1);
                    break;
                }
                /* Fallback for filesystems without write_at: rewrite the file. */
                if (arg3 > SYS_FILE_IO_LIMIT || file->cursor > SYS_FILE_IO_LIMIT - arg3) {
                    regs->eax = (unsigned int)-1;
                    break;
                }

                unsigned int new_size = file->entry.size;
                if (new_size < file->cursor + arg3) new_size = file->cursor + arg3;
                if (new_size > SYS_FILE_IO_LIMIT) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                unsigned char* contents = (unsigned char*)malloc(new_size ? new_size : 1);
                if (!contents) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                if (file->entry.size && vfs_read_at(&file->entry, 0, contents, file->entry.size) != (int)file->entry.size) {
                    free(contents);
                    regs->eax = (unsigned int)-1;
                    break;
                }
                if (new_size > file->entry.size) {
                    memset(contents + file->entry.size, 0, new_size - file->entry.size);
                }
                memcpy(contents + file->cursor, buf, arg3);
                int result = vfs_write_file(file->path, contents, new_size);
                free(contents);
                if (result == 0 && vfs_find_file(file->path, &file->entry) == 0) {
                    file->cursor += arg3;
                    regs->eax = arg3;
                } else {
                    regs->eax = (unsigned int)-1;
                }
                } else {
                    regs->eax = (unsigned int)-1;
                }
            } else if (fd == FD_STDOUT) {
                if (g_pipe_active && pipe_has_output()) {
                    /* The write that fills the capture succeeds (the rest is
                     * dropped); once it is full, writes fail with EPIPE. */
                    if (count && pipe_output_full()) {
                        regs->eax = (unsigned int)-32;   /* -EPIPE */
                    } else {
                        (void)syscall_pipe_write(buf, (unsigned int)count);
                        regs->eax = (unsigned int)count;
                    }
                } else if (syscall_graphics_mode_active()) {
                    syscall_defer_console_write(buf, (unsigned int)count, 0);
                    regs->eax = (unsigned int)count;
                } else {
                    syscall_console_write(buf, (unsigned int)count, 0);
                    regs->eax = (unsigned int)count;
                }
            } else if (fd == FD_STDERR) {
                syscall_write_stderr(buf, (unsigned int)count);
                regs->eax = (unsigned int)count;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_READ: {
            // arg1 = fd, arg2 = buffer pointer, arg3 = count
            int fd = (int)arg1;
            char* buf = (char*)arg2;
            size_t count = (size_t)arg3;

            if (count > SYS_FILE_IO_LIMIT ||
                (count && !syscall_user_range_valid(regs, arg2, (unsigned int)count))) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (!buf || count == 0) {
                regs->eax = 0;
                break;
            }

            int rslot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (rslot >= 0 && g_fds[rslot].device == FD_DEVICE_INPUT) {
                regs->eax = (unsigned int)input_read(g_fds[rslot].cursor, buf, (unsigned int)count,
                                                     (g_fds[rslot].flags & OPEN_NONBLOCK) != 0);
                break;
            }
            if (rslot >= 0 && g_fds[rslot].shm) {
                fd_table_t* f = &g_fds[rslot];
                int got = (f->flags & OPEN_ACCMODE) == OPEN_WRONLY ? -EBADF
                        : shm_read(f->shm - 1, f->cursor, buf, (unsigned int)count);
                if (got > 0) f->cursor += (unsigned int)got;
                regs->eax = (unsigned int)got;
                break;
            }
            if (rslot >= 0 && g_fds[rslot].device) {
                int device = g_fds[rslot].device;
                if (device == FD_DEVICE_ZERO) memset(buf, 0, count);
                if (device == FD_DEVICE_RANDOM) random_get_bytes(buf, (unsigned int)count);
                regs->eax = device == FD_DEVICE_ZERO || device == FD_DEVICE_RANDOM ? (unsigned int)count : 0;
                break;
            }
            if (rslot >= 0 && g_fds[rslot].pty) {
                regs->eax = (unsigned int)pty_read(g_fds[rslot].pty - 1, g_fds[rslot].pty_master, buf,
                                                   (unsigned int)count, (g_fds[rslot].flags & OPEN_NONBLOCK) != 0);
                break;
            }
            if (rslot >= 0 && g_fds[rslot].unix_sock) {
                unix_iov_t iov = { buf, (unsigned int)count };
                regs->eax = (unsigned int)syscall_unix_recv(g_fds[rslot].unix_sock - 1, &iov, 1, 0,
                    (g_fds[rslot].flags & OPEN_NONBLOCK) != 0, (int*)0, 0, (unix_addr_t*)0, (int*)0);
                break;
            }
            if (rslot >= 0 && g_fds[rslot].sock) {
                regs->eax = (unsigned int)sock_recv(g_fds[rslot].sock - 1, buf, (unsigned int)count,
                                                    (g_fds[rslot].flags & OPEN_NONBLOCK) != 0, 0, 0, 0);
                break;
            }
            if (rslot >= 0) {
                if (g_fds[rslot].pipe) {
                    if (g_fds[rslot].pipe_write) {
                        regs->eax = (unsigned int)-1;
                        break;
                    }
                    pipe_buf_t* p = g_fds[rslot].pipe;
                    int nonblock = (g_fds[rslot].flags & OPEN_NONBLOCK) != 0;
                    unsigned int got = 0;
                    asm volatile("sti" ::: "memory");
                    while (got == 0 && count > 0) {
                        while (p->count > 0 && got < count) {
                            buf[got++] = p->data[p->head];
                            p->head = (p->head + 1u) % PIPE_BUF_SIZE;
                            p->count--;
                        }
                        if (got > 0 || p->writers <= 0 || nonblock) break;
                        if (usercmd_wait_interrupted()) break;
                        sched_sleep_ms(2u);
                    }
                    asm volatile("cli" ::: "memory");
                    /* Empty and still open: EAGAIN in non-blocking mode. */
                    if (got == 0 && count > 0 && nonblock && p->writers > 0) regs->eax = (unsigned int)-11;
                    else regs->eax = got;
                    break;
                }
                if ((g_fds[rslot].flags & OPEN_ACCMODE) != OPEN_WRONLY) {
                    int bytes = vfs_read_at(&g_fds[rslot].entry, g_fds[rslot].cursor, buf, count);
                    if (bytes > 0) g_fds[rslot].cursor += (unsigned int)bytes;
                    regs->eax = (unsigned int)(bytes >= 0 ? bytes : -1);
                } else {
                    regs->eax = (unsigned int)-1;
                }
            } else if (fd == FD_STDIN) {
                if (g_pipe_active && pipe_has_input()) {
                    int bytes = syscall_pipe_read(buf, (unsigned int)count);
                    regs->eax = (unsigned int)(bytes >= 0 ? bytes : -1);
                } else if (g_terminal && g_terminal->read) {
                    int nonblock = (g_stdio_status_flags[0] & OPEN_NONBLOCK) != 0;
                    asm volatile("sti" ::: "memory");
                    int r = g_terminal->read(buf, (unsigned int)count, nonblock);
                    asm volatile("cli" ::: "memory");
                    if (r == TERM_READ_INTERRUPT) {
                        if (usercmd_is_running()) usercmd_terminate(130);
                        regs->eax = (unsigned int)-4; /* EINTR */
                    } else {
                        regs->eax = (unsigned int)r;
                    }
                } else {
                    size_t read_bytes = 0;
                    asm volatile("sti" ::: "memory");
                    while (read_bytes < count) {
                        char c = get_char();
                        if (c == 0x03) { // Ctrl+C
                            print_string("^C\n");
                            if (usercmd_is_running()) {
                                usercmd_terminate(130);
                            }
                            regs->eax = (unsigned int)-1;
                            break;
                        }
                        buf[read_bytes++] = c;
                        print_char(c); // Echo character
                        if (c == '\n' || c == '\r') {
                            break;
                        }
                    }
                    asm volatile("cli" ::: "memory");
                    if (regs->eax != (unsigned int)-1) {
                        regs->eax = (unsigned int)read_bytes;
                    }
                }
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_OPEN: {
            // Linux i386 open(path, flags, mode); this VFS currently supports read-only opens.
            const char* filename = (const char*)arg1;
            unsigned int flags = arg2;
            char absolute_path[128];
            if (!filename || (flags & OPEN_ACCMODE) == 3 || (flags & ~OPEN_SUPPORTED) != 0 ||
                syscall_absolute_path(filename, absolute_path) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }

            int found_fd = syscall_alloc_fd_slot();
            int fd_num = syscall_alloc_fd_num(usercmd_current_pid());

            if (found_fd == -1 || fd_num == -1) {
                regs->eax = (unsigned int)-1; // No free FDs
                break;
            }

            int pty_number = syscall_pty_path(absolute_path);
            if (pty_number != -1) {
                int id = pty_number, r;
                int master = pty_number == -2;
                if (master) r = pty_create(&id);
                else r = id >= PTY_MAX ? -ENOENT : pty_open_slave(id, usercmd_current_pid(), !(flags & OPEN_NOCTTY));
                if (r < 0) {
                    regs->eax = (unsigned int)r;
                    break;
                }
                memset(&g_fds[found_fd], 0, sizeof(g_fds[found_fd]));
                g_fds[found_fd].in_use = 1;
                g_fds[found_fd].fd_num = fd_num;
                g_fds[found_fd].flags = flags & (OPEN_ACCMODE | OPEN_NONBLOCK);
                g_fds[found_fd].owner = usercmd_current_pid();
                g_fds[found_fd].pty = id + 1;
                g_fds[found_fd].pty_master = master;
                memcpy(g_fds[found_fd].path, absolute_path, strlen(absolute_path) + 1);
                regs->eax = (unsigned int)fd_num;
                break;
            }

            const char* shm_name = syscall_shm_name(absolute_path);
            if (shm_name) {
                unsigned int access = (flags & OPEN_ACCMODE) == OPEN_RDONLY ? CYK_PERMISSION_READ
                                    : (flags & OPEN_ACCMODE) == OPEN_WRONLY ? CYK_PERMISSION_WRITE
                                    : CYK_PERMISSION_READ | CYK_PERMISSION_WRITE;
                if ((flags & OPEN_TRUNC) && (flags & OPEN_ACCMODE) == OPEN_RDONLY) {
                    regs->eax = (unsigned int)-EACCES;
                    break;
                }
                int id;
                int r = shm_open_name(shm_name,
                                      ((flags & OPEN_CREAT) ? SHM_OPEN_CREATE : 0) |
                                      ((flags & OPEN_EXCL) ? SHM_OPEN_EXCLUSIVE : 0) |
                                      ((flags & OPEN_TRUNC) ? SHM_OPEN_TRUNCATE : 0),
                                      access, arg3, &id);
                if (r < 0) {
                    regs->eax = (unsigned int)r;
                    break;
                }
                regs->eax = (unsigned int)syscall_install_shm_fd(found_fd, fd_num, id, flags, absolute_path);
                break;
            }

            int device = syscall_device_for_path(absolute_path);
            unsigned int input_generation = 0;
            if (device == FD_DEVICE_INPUT) {
                int grab = input_open(&input_generation);
                if (grab < 0) {
                    regs->eax = (unsigned int)grab;
                    break;
                }
            }
            if (device) {
                memset(&g_fds[found_fd], 0, sizeof(g_fds[found_fd]));
                g_fds[found_fd].cursor = input_generation;
                g_fds[found_fd].in_use = 1;
                g_fds[found_fd].fd_num = fd_num;
                g_fds[found_fd].flags = flags;
                g_fds[found_fd].owner = usercmd_current_pid();
                g_fds[found_fd].device = device;
                memcpy(g_fds[found_fd].path, absolute_path, strlen(absolute_path) + 1);
                regs->eax = (unsigned int)fd_num;
                break;
            }

            int found = vfs_find_file(absolute_path, &g_fds[found_fd].entry) == 0;
            if (!found && (flags & OPEN_CREAT)) {
                if (vfs_write_file(absolute_path, 0, 0) != 0 ||
                    vfs_find_file(absolute_path, &g_fds[found_fd].entry) != 0) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                if (permissions_create(absolute_path, arg3, 0) != 0) {
                    (void)vfs_delete_file(absolute_path);
                    regs->eax = (unsigned int)-1;
                    break;
                }
                found = 1;
            } else if (found && (flags & OPEN_CREAT) && (flags & OPEN_EXCL)) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (found && (g_fds[found_fd].entry.attributes & 0x10)) found = 0;
            if (found && permissions_check(absolute_path,
                (flags & OPEN_ACCMODE) == OPEN_RDONLY ? CYK_PERMISSION_READ :
                (flags & OPEN_ACCMODE) == OPEN_WRONLY ? CYK_PERMISSION_WRITE :
                CYK_PERMISSION_READ | CYK_PERMISSION_WRITE) != 0) found = 0;
            if (found && (flags & OPEN_TRUNC)) {
                if ((flags & OPEN_ACCMODE) == 0 || vfs_write_file(absolute_path, 0, 0) != 0 ||
                    vfs_find_file(absolute_path, &g_fds[found_fd].entry) != 0) found = 0;
            }
            if (found) {
                memset(&g_fds[found_fd], 0, sizeof(g_fds[found_fd]));
                g_fds[found_fd].in_use = 1;
                g_fds[found_fd].fd_num = fd_num;
                g_fds[found_fd].flags = flags;
                g_fds[found_fd].owner = usercmd_current_pid();
                vfs_find_file(absolute_path, &g_fds[found_fd].entry);
                g_fds[found_fd].cursor = (flags & OPEN_APPEND) ? g_fds[found_fd].entry.size : 0;
                unsigned int path_length = strlen(absolute_path);
                memcpy(g_fds[found_fd].path, absolute_path, path_length);
                g_fds[found_fd].path[path_length] = '\0';
                regs->eax = (unsigned int)fd_num;
            } else {
                regs->eax = (unsigned int)-1; // File not found
            }
            break;
        }

        case SYS_CLOSE: {
            int fd = (int)arg1;
            int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (slot >= 0) {
                syscall_close_fd_slot(slot);
                regs->eax = 0;
            } else if (fd >= 0 && fd <= 2) {
                /* The implicit console descriptors have no slot. Closing one
                 * succeeds (programs close stdout at exit and check the
                 * result); the console stays reachable through it. */
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-9; /* -EBADF */
            }
            break;
        }

        case SYS_FSYNC: {
            int fd = (int)arg1;
            int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (slot >= 0) {
                /* Always flush: a dup of this descriptor may hold the writes. */
                regs->eax = vfs_sync() < 0 ? (unsigned int)-5 /* -EIO */ : 0;
            } else {
                /* The console descriptors have nothing to flush. */
                regs->eax = (fd >= 0 && fd <= 2) ? 0 : (unsigned int)-9 /* -EBADF */;
            }
            break;
        }

        case SYS_SYNC: {
            (void)vfs_sync();
            regs->eax = 0;
            break;
        }

        case SYS_PIPE: {
            int* pipefd = (int*)arg1;
            unsigned int owner = usercmd_current_pid();
            int s0 = syscall_alloc_fd_slot();
            if (s0 < 0) { regs->eax = (unsigned int)-1; break; }
            int fd0 = syscall_alloc_fd_num(owner);
            if (fd0 < 0) { regs->eax = (unsigned int)-1; break; }
            g_fds[s0].in_use = 1;
            g_fds[s0].owner = owner;
            g_fds[s0].fd_num = fd0;

            int s1 = syscall_alloc_fd_slot();
            if (s1 < 0) { memset(&g_fds[s0], 0, sizeof(g_fds[s0])); regs->eax = (unsigned int)-1; break; }
            int fd1 = syscall_alloc_fd_num(owner);
            if (fd1 < 0) { memset(&g_fds[s0], 0, sizeof(g_fds[s0])); regs->eax = (unsigned int)-1; break; }

            pipe_buf_t* p = (pipe_buf_t*)kcalloc(1u, sizeof(pipe_buf_t));   /* shared by fork */
            if (!p) { memset(&g_fds[s0], 0, sizeof(g_fds[s0])); regs->eax = (unsigned int)-1; break; }
            p->readers = 1;
            p->writers = 1;

            memset(&g_fds[s0], 0, sizeof(g_fds[s0]));
            g_fds[s0].in_use = 1;
            g_fds[s0].owner = owner;
            g_fds[s0].fd_num = fd0;
            g_fds[s0].pipe = p;
            g_fds[s0].pipe_write = 0;

            memset(&g_fds[s1], 0, sizeof(g_fds[s1]));
            g_fds[s1].in_use = 1;
            g_fds[s1].owner = owner;
            g_fds[s1].fd_num = fd1;
            g_fds[s1].pipe = p;
            g_fds[s1].pipe_write = 1;
            g_fds[s1].flags = OPEN_WRONLY;

            pipefd[0] = fd0;
            pipefd[1] = fd1;
            regs->eax = 0;
            break;
        }

        case SYS_DUP: {
            int oldfd = (int)arg1;
            unsigned int owner = usercmd_current_pid();
            int src = syscall_find_fd_slot(owner, oldfd);
            if (src < 0) { regs->eax = (unsigned int)-1; break; }
            int dst = syscall_alloc_fd_slot();
            int newfd = syscall_alloc_fd_num(owner);
            if (dst < 0 || newfd < 0) { regs->eax = (unsigned int)-1; break; }
            g_fds[dst] = g_fds[src];
            g_fds[dst].fd_num = newfd;
            g_fds[dst].cloexec = 0;
            syscall_fd_add_ref(dst);
            regs->eax = (unsigned int)newfd;
            break;
        }

        case SYS_DUP2: {
            int oldfd = (int)arg1;
            int newfd = (int)arg2;
            if (newfd < 0 || newfd >= FD_NUM_LIMIT) { regs->eax = (unsigned int)-1; break; }
            unsigned int owner = usercmd_current_pid();
            int src = syscall_find_fd_slot(owner, oldfd);
            if (src < 0) { regs->eax = (unsigned int)-1; break; }
            if (oldfd == newfd) { regs->eax = (unsigned int)newfd; break; }
            int existing = syscall_find_fd_slot(owner, newfd);
            if (existing >= 0) syscall_close_fd_slot(existing);
            int dst = syscall_alloc_fd_slot();
            if (dst < 0) { regs->eax = (unsigned int)-1; break; }
            g_fds[dst] = g_fds[src];
            g_fds[dst].fd_num = newfd;
            g_fds[dst].cloexec = 0;
            syscall_fd_add_ref(dst);
            regs->eax = (unsigned int)newfd;
            break;
        }

        case SYS_BRK: {
            if (usercmd_is_app_started()) {
                regs->eax = usercmd_app_brk(arg1);
                break;
            }
            unsigned int current = (unsigned int)sbrk(0);
            unsigned int requested = arg1;
            if (requested >= HEAP_START_ADDR && requested <= heap_get_max_addr()) {
                int difference = (int)(requested - current);
                if (sbrk(difference) != (void*)-1) current = (unsigned int)sbrk(0);
            }
            regs->eax = current;
            break;
        }

        case SYS_SBRK: {
            void* res = usercmd_is_app_started()
                ? usercmd_app_sbrk((int)arg1)
                : sbrk((int)arg1);
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CLEAR: {
            clear_screen();
            regs->eax = 0;
            break;
        }

        case SYS_SET_CURSOR: {
            // arg1 = col, arg2 = row
            if (arg1 >= VGA_WIDTH || arg2 >= VGA_HEIGHT) {
                regs->eax = (unsigned int)-1;
                break;
            }
            unsigned short pos = (arg2 * VGA_WIDTH + arg1);
            outb(0x3D4, 0x0E);
            outb(0x3D5, (pos >> 8) & 0xFF);
            outb(0x3D4, 0x0F);
            outb(0x3D5, pos & 0xFF);
            regs->eax = 0;
            break;
        }

        case SYS_GET_KEY: {
            asm volatile("sti" ::: "memory");
            char c = get_char();
            asm volatile("cli" ::: "memory");
            if (c == 0x03) { // Ctrl+C
                print_string("^C\n");
                if (usercmd_is_running()) {
                    usercmd_terminate(130);
                }
            }
            regs->eax = (unsigned char)c;
            break;
        }

        case SYS_HAS_KEY: {
            regs->eax = (unsigned int)has_key();
            break;
        }

        case SYS_TRY_GET_KEY: {
            cyk_keyboard_driver_t* kbd = modload_get_keyboard_driver();
            int key = (kbd && kbd->try_get_char) ? kbd->try_get_char() : -1;
            if (key < 0) {
                usb_poll();
                key = (kbd && kbd->try_get_char) ? kbd->try_get_char() : -1;
            }
            regs->eax = (unsigned int)key;
            break;
        }

        case SYS_TRY_KEY_EVENT: {
            /* While /dev/input is grabbed the keyboard belongs to its reader. */
            regs->eax = input_irq_grabbed() ? (unsigned int)-1 : (unsigned int)syscall_try_key_event();
            break;
        }

        case SYS_GET_TICKS_MS: {
            regs->eax = idt_get_millis();
            break;
        }

        case SYS_SLEEP: {
            asm volatile("sti" ::: "memory");
            /* Timer-based sleep; the old busy loop ran far too fast. */
            sched_sleep_ms((arg1 > 4000000u ? 4000000u : arg1) * 1000u);
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_MSLEEP: {
            asm volatile("sti" ::: "memory");
            sched_sleep_ms(arg1);
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_YIELD: {
            asm volatile("sti" ::: "memory");
            sched_yield();
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_FAT_READ: {
            // arg1 = filename, arg2 = buffer, arg3 = max_bytes
            char absolute_path[128];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                permissions_check(absolute_path, CYK_PERMISSION_READ) == 0
                ? vfs_read_file_by_name(absolute_path, (void*)arg2, arg3) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_FAT_WRITE: {
            // arg1 = filename, arg2 = data, arg3 = size
            char absolute_path[128];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                (permissions_check(absolute_path, CYK_PERMISSION_WRITE) == 0 ||
                 vfs_find_file(absolute_path, &(vfs_file_t){0}) != 0)
                ? vfs_write_file(absolute_path, (const void*)arg2, arg3) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_FAT_DELETE: {
            // arg1 = filename
            char absolute_path[128];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0
                ? vfs_delete_file(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_MKDIR:
        case SYS_CYK_MKDIR: {
            // arg1 = path
            char absolute_path[128];
            int res = syscall_dir_path((const char*)arg1, absolute_path) == 0
                ? vfs_mkdir(absolute_path) : -1;
            if (res == 0 && permissions_create(absolute_path, arg2, 1) != 0) {
                (void)vfs_rmdir(absolute_path);
                res = -1;
            }
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_RMDIR:
        case SYS_CYK_RMDIR: {
            char absolute_path[128];
            int res = syscall_dir_path((const char*)arg1, absolute_path) == 0
                ? vfs_rmdir(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CHDIR:
        case SYS_CYK_CHDIR: {
            // arg1 = path
            char absolute_path[128];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                permissions_check(absolute_path, CYK_PERMISSION_EXEC) == 0 ? 0 : -1;
            unsigned int pid = usercmd_current_pid();
            if (res == 0 && !pid) {
                res = vfs_chdir(absolute_path);   /* CykShell or the kernel */
            } else if (res == 0) {
                char normalized[128];
                vfs_file_t dir;
                if (syscall_normalize_path(absolute_path, normalized) != 0) {
                    res = -1;
                } else if (normalized[1] && (vfs_find_file(normalized, &dir) != 0 || !(dir.attributes & 0x10))) {
                    res = -1;   /* errno comes from syscall_path_errno */
                } else {
                    cwd_record_t* record = syscall_cwd_record(pid, 1);
                    if (record) memcpy(record->path, normalized, strlen(normalized) + 1);
                    else res = -ENOMEM;
                }
            }
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CYK_GETCWD: {
            // arg1 = buffer, arg2 = max_bytes
            int res = syscall_getcwd_of(usercmd_current_pid(), (char*)arg1, (unsigned int)arg2);
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_GETCWD: {
            int res = syscall_getcwd_of(usercmd_current_pid(), (char*)arg1, arg2);
            regs->eax = res < 0 ? (unsigned int)-1 : arg1;
            break;
        }

        case SYS_UNLINK: {
            char absolute_path[128];
            if (syscall_absolute_path((const char*)arg1, absolute_path) != 0) {
                regs->eax = (unsigned int)-1;
            } else if (syscall_shm_name(absolute_path)) {
                regs->eax = (unsigned int)shm_unlink_name(syscall_shm_name(absolute_path));
            } else if (syscall_unix_unlink(absolute_path) == 0) {
                regs->eax = 0;   /* the name of a listening or bound socket */
            } else {
                regs->eax = (unsigned int)vfs_delete_file(absolute_path);
            }
            break;
        }

        case SYS_MEMFD_CREATE: {
            int slot = syscall_alloc_fd_slot();
            int fd_num = syscall_alloc_fd_num(usercmd_current_pid());
            int id;
            if (slot < 0 || fd_num < 0) {
                regs->eax = (unsigned int)-EMFILE;
            } else if ((arg2 & ~SYS_MFD_CLOEXEC) != 0) {
                regs->eax = (unsigned int)-EINVAL;
            } else {
                int r = shm_create_anonymous(0, &id);
                regs->eax = (unsigned int)(r < 0 ? r
                    : syscall_install_shm_fd(slot, fd_num, id, OPEN_RDWR, "/DEV/SHM/(MEMFD)"));
            }
            break;
        }

        case SYS_FTRUNCATE: {
            int slot = syscall_find_fd_slot(usercmd_current_pid(), (int)arg1);
            if (slot < 0 || g_fds[slot].pipe || g_fds[slot].sock || g_fds[slot].unix_sock || g_fds[slot].device ||
                g_fds[slot].pty) {
                regs->eax = (unsigned int)(slot < 0 ? -EBADF : -EINVAL);
            } else if ((g_fds[slot].flags & OPEN_ACCMODE) == OPEN_RDONLY || (int)arg2 < 0) {
                regs->eax = (unsigned int)((int)arg2 < 0 ? -EINVAL : -EBADF);
            } else if (g_fds[slot].shm) {
                regs->eax = (unsigned int)shm_truncate(g_fds[slot].shm - 1, arg2);
            } else if (vfs_truncate(g_fds[slot].path, arg2) != 0) {
                regs->eax = (unsigned int)-EIO;
            } else {
                (void)vfs_find_file(g_fds[slot].path, &g_fds[slot].entry);
                g_fds[slot].written = 1;
                regs->eax = 0;
            }
            break;
        }

        case SYS_TRUNCATE: {
            char path[128];
            vfs_file_t file;
            if ((int)arg2 < 0) regs->eax = (unsigned int)-EINVAL;
            else if (syscall_absolute_path((const char*)arg1, path) != 0 || vfs_find_file(path, &file) != 0)
                regs->eax = (unsigned int)-ENOENT;
            else if (file.attributes & 0x10) regs->eax = (unsigned int)-EISDIR;
            else if (permissions_check(path, CYK_PERMISSION_WRITE) != 0) regs->eax = (unsigned int)-EACCES;
            else regs->eax = vfs_truncate(path, arg2) == 0 ? 0 : (unsigned int)-EIO;
            break;
        }

        case SYS_RENAME: {
            char from[128], to[128];
            if (syscall_absolute_path((const char*)arg1, from) != 0 ||
                syscall_absolute_path((const char*)arg2, to) != 0) {
                regs->eax = (unsigned int)-2;   /* -ENOENT */
                break;
            }
            int result = vfs_rename(from, to);
            if (result == 0) syscall_rename_open_paths(from, to);
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_STAT: {
            char absolute_path[128];
            const char* path = absolute_path;
            unsigned int* statbuf = (unsigned int*)arg2;
            if (!statbuf || syscall_absolute_path((const char*)arg1, absolute_path) != 0 ||
                permissions_check(absolute_path, 0) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (syscall_device_for_path(absolute_path)) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[3] = 0020666;   /* S_IFCHR */
                statbuf[4] = 1;
                regs->eax = 0;
                break;
            }
            vfs_file_t file;
            if (vfs_find_file(path, &file) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            memset(statbuf, 0, 13 * sizeof(unsigned int));
            unsigned int mode = 0, uid = 0, gid = 0;
            if (permissions_get(path, &mode, &uid, &gid) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            statbuf[1] = file.first_cluster;
            statbuf[2] = uid;
            statbuf[3] = mode;
            statbuf[4] = 1;
            statbuf[5] = gid;
            statbuf[7] = file.size;
            statbuf[8] = 512;
            statbuf[9] = (file.size + 511) / 512;
            regs->eax = 0;
            break;
        }

        case SYS_CHMOD:
        case SYS_CHOWN:
        case SYS_ACCESS: {
            char absolute_path[128];
            if (syscall_absolute_path((const char*)arg1, absolute_path) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (syscall_num == SYS_ACCESS && syscall_device_for_path(absolute_path)) {
                regs->eax = (arg2 & 1) ? (unsigned int)-EACCES : 0;   /* devices are rw, not executable */
                break;
            }
            if (syscall_num == SYS_CHMOD) regs->eax = (unsigned int)permissions_chmod(absolute_path, arg2);
            else if (syscall_num == SYS_CHOWN) regs->eax = (unsigned int)permissions_chown(absolute_path, arg2, arg3);
            else {
                unsigned int requested = 0;
                if (arg2 & 4) requested |= CYK_PERMISSION_READ;
                if (arg2 & 2) requested |= CYK_PERMISSION_WRITE;
                if (arg2 & 1) requested |= CYK_PERMISSION_EXEC;
                regs->eax = (unsigned int)permissions_check(absolute_path, requested);
            }
            break;
        }

        case SYS_GETUID: regs->eax = permissions_uid(); break;
        case SYS_GETGID: regs->eax = permissions_gid(); break;
        case SYS_GETPPID: {
            /* A forked task's parent; the foreground program (and an
             * orphan) belongs to the shell, process 1. */
            unsigned int parent = sched_current_parent_pid();
            regs->eax = parent ? parent : 1;
            break;
        }
        case SYS_GETPID: {
            unsigned int pid = usercmd_current_pid();
            /* The kernel/shell is process 1. */
            regs->eax = pid ? pid : 1;
            break;
        }
        case SYS_UMASK: regs->eax = permissions_set_umask(arg1); break;
        case SYS_SETUID: regs->eax = (unsigned int)permissions_set_uid(arg1); break;
        case SYS_SETGID: regs->eax = (unsigned int)permissions_set_gid(arg1); break;

        case SYS_FSTAT: {
            int fd = (int)arg1;
            unsigned int* statbuf = (unsigned int*)arg2;
            if (!statbuf) {
                regs->eax = (unsigned int)-1;
                break;
            }
            /* Same struct stat layout as SYS_STAT: dev, ino, uid, mode,
             * nlink, gid, rdev, size, blksize, blocks, atime, mtime, ctime. */
            int fslot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (fslot < 0) {
                if (fd >= 0 && fd <= 2) {
                    memset(statbuf, 0, 13 * sizeof(unsigned int));
                    statbuf[3] = 0020666; // S_IFCHR
                    statbuf[4] = 1;
                    regs->eax = 0;
                    break;
                }
                regs->eax = (unsigned int)-1;
                break;
            }
            if (g_fds[fslot].device || g_fds[fslot].pty) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[3] = 0020666; // S_IFCHR
                statbuf[4] = 1;
                regs->eax = 0;
                break;
            }
            if (g_fds[fslot].shm) {
                unsigned int mode, uid, gid, size = shm_size(g_fds[fslot].shm - 1);
                shm_stat(g_fds[fslot].shm - 1, &mode, &uid, &gid);
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[1] = (unsigned int)g_fds[fslot].shm;
                statbuf[2] = uid;
                statbuf[3] = 0100000u | mode;   /* S_IFREG */
                statbuf[4] = 1;
                statbuf[5] = gid;
                statbuf[7] = size;
                statbuf[8] = 4096;
                statbuf[9] = (size + 511u) / 512u;
                regs->eax = 0;
                break;
            }
            if (g_fds[fslot].sock || g_fds[fslot].unix_sock) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[3] = 0140777; // S_IFSOCK
                statbuf[4] = 1;
                regs->eax = 0;
                break;
            }
            if (g_fds[fslot].pipe) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[3] = 0010600; // S_IFIFO
                statbuf[4] = 1;
                regs->eax = 0;
                break;
            }
            memset(statbuf, 0, 13 * sizeof(unsigned int));
            unsigned int mode = 0, uid = 0, gid = 0;
            if (permissions_get(g_fds[fslot].path, &mode, &uid, &gid) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            statbuf[1] = g_fds[fslot].entry.first_cluster;
            statbuf[2] = uid;
            statbuf[3] = mode;
            statbuf[4] = 1;
            statbuf[5] = gid;
            statbuf[7] = g_fds[fslot].entry.size;
            statbuf[8] = 512;
            statbuf[9] = (g_fds[fslot].entry.size + 511) / 512;
            regs->eax = 0;
            break;
        }

        case SYS_LSEEK: {
            int fd = (int)arg1;
            int offset = (int)arg2;
            unsigned int base;
            int lslot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (lslot >= 0 && g_fds[lslot].device) {
                regs->eax = 0;
                break;
            }
            if (lslot < 0 || g_fds[lslot].pipe || g_fds[lslot].sock || g_fds[lslot].unix_sock || g_fds[lslot].pty) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if ((int)arg3 == 0) base = 0;
            else if ((int)arg3 == 1) base = g_fds[lslot].cursor;
            else if ((int)arg3 == 2)
                base = g_fds[lslot].shm ? shm_size(g_fds[lslot].shm - 1) : g_fds[lslot].entry.size;
            else {
                regs->eax = (unsigned int)-1;
                break;
            }
            unsigned int magnitude = 0U - (unsigned int)offset;
            if (offset < 0 && magnitude > base) {
                regs->eax = (unsigned int)-1;
                break;
            }
            unsigned int next = offset < 0 ? base - magnitude : base + (unsigned int)offset;
            if (next < base && offset >= 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            g_fds[lslot].cursor = next;
            regs->eax = next;
            break;
        }

        case SYS_SOUND_TONE: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->tone) {
                snd->tone(arg1, arg2);
                regs->eax = 0;
            } else if (arg1 > 0 && arg2 > 0) {
                // Kernel fallback PC speaker driver
                unsigned int frequency = arg1;
                unsigned int milliseconds = arg2;
                if (frequency < 20u)  frequency = 20u;
                if (frequency > 20000u)  frequency = 20000u;
                unsigned int divisor = 1193182U / frequency;
                if (divisor == 0)       divisor = 1;
                if (divisor > 0xFFFF)   divisor = 0xFFFF;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(divisor & 0xFF));
                outb(0x42, (unsigned char)(divisor >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(milliseconds);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_CHIME: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->chime) {
                snd->chime();
                regs->eax = 0;
            } else {
                // Kernel fallback chime: 784 Hz (180ms) then 988 Hz (240ms)
                unsigned int d1 = 1193182U / 784;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(d1 & 0xFF));
                outb(0x42, (unsigned char)(d1 >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(180);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                msecwait(60);
                unsigned int d2 = 1193182U / 988;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(d2 & 0xFF));
                outb(0x42, (unsigned char)(d2 >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(240);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            }
            break;
        }

        case SYS_SOUND_SET_VOLUME: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->set_volume) {
                regs->eax = (unsigned int)snd->set_volume(arg1);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_PLAY_SAMPLE: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->play_sample) {
                regs->eax = (unsigned int)snd->play_sample(
                    (const unsigned char*)arg1, arg2, regs->edx);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_STOP: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->stop) {
                regs->eax = (unsigned int)snd->stop();
            } else {
                // Kernel fallback: silence the PC speaker
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            }
            break;
        }

        case SYS_SOUND_STREAM_OPEN: {
            cyk_sound_driver_t* d = g_stream_driver ? g_stream_driver
                                                    : syscall_find_sound_driver(SOUND_CAP_STREAM);
            int r = -19; /* ENODEV */
            if (d) {
                r = d->stream_open(arg1);
                if (r > 0) g_stream_driver = d;
                else r = -22; /* EINVAL: unsupported rate */
            }
            regs->eax = (unsigned int)r;
            break;
        }

        case SYS_SOUND_STREAM_WRITE: {
            regs->eax = g_stream_driver
                ? (unsigned int)g_stream_driver->stream_write((const void*)arg1, arg2 & ~3u)
                : (unsigned int)-9; /* EBADF: no open stream */
            break;
        }

        case SYS_SOUND_STREAM_QUEUED: {
            regs->eax = g_stream_driver ? (unsigned int)g_stream_driver->stream_queued()
                                        : (unsigned int)-9;
            break;
        }

        case SYS_SOUND_STREAM_CLOSE: {
            if (g_stream_driver) {
                g_stream_driver->stream_close();
                g_stream_driver = (cyk_sound_driver_t*)0;
            }
            regs->eax = 0;
            break;
        }

        case SYS_SOUND_SPEAKER: {
            cyk_sound_driver_t* d = syscall_find_sound_driver(SOUND_CAP_SPEAKER);
            if (d) {
                d->tone_set(arg1);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-19;
            }
            break;
        }

        case SYS_MOUSE_POLL: {
            cyk_mouse_driver_t* mouse = modload_get_mouse_driver();
            if (input_irq_grabbed()) {
                regs->eax = (unsigned int)-EBUSY;   /* /dev/input reads the mouse */
                break;
            }
            if (!mouse || !mouse->poll) {
                regs->eax = (unsigned int)-19;   /* ENODEV */
                break;
            }
            /* Keep the pointer inside the current screen. */
            cyk_display_driver_t* dpy = modload_get_display_driver();
            cyk_display_info_t info;
            if (mouse->set_bounds && dpy && dpy->get_info && dpy->get_info(&info) == 0) {
                /* Text mode: an 8x16 grid per character cell, as the terminal uses. */
                if (info.pixel_format == CYK_PIXEL_TEXT16) mouse->set_bounds(80 * 8, 25 * 16);
                else mouse->set_bounds((int)info.width, (int)info.height);
            }
            regs->eax = (unsigned int)mouse->poll((cyk_mouse_state_t*)arg1);
            break;
        }

        case SYS_TIME: {
            unsigned int seconds;
            rtc_now(&seconds, (unsigned int*)0);
            if (arg1) *(unsigned int*)arg1 = seconds;
            regs->eax = seconds;
            break;
        }

        case SYS_GETTIMEOFDAY: {
            unsigned int seconds, micro;
            rtc_now(&seconds, &micro);
            if (arg1) {
                ((unsigned int*)arg1)[0] = seconds;
                ((unsigned int*)arg1)[1] = micro;
            }
            if (arg2) {   /* struct timezone: UTC */
                ((int*)arg2)[0] = 0;
                ((int*)arg2)[1] = 0;
            }
            regs->eax = 0;
            break;
        }

        case SYS_CLOCK_GETTIME: {
            /* 0 REALTIME; 1 MONOTONIC, 4 MONOTONIC_RAW, 7 BOOTTIME (since boot) */
            unsigned int* ts = (unsigned int*)arg2;
            if (arg1 == 0) {
                unsigned int seconds, micro;
                rtc_now(&seconds, &micro);
                ts[0] = seconds;
                ts[1] = micro * 1000u;
                regs->eax = 0;
            } else if (arg1 == 1 || arg1 == 4 || arg1 == 7) {
                unsigned int ms = idt_get_millis();
                ts[0] = ms / 1000u;
                ts[1] = (ms % 1000u) * 1000000u;
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-22;  /* EINVAL */
            }
            break;
        }

        case SYS_GETRANDOM: {
            /* Flags (GRND_NONBLOCK, GRND_RANDOM) need no special handling: the
             * generator is seeded during boot and never blocks. */
            if (arg2) random_get_bytes((void*)arg1, arg2);
            regs->eax = arg2;
            break;
        }

        case SYS_SOUND_GET_CAPS: {
            /* Union of every loaded sound driver's capabilities. */
            cyk_sound_driver_t* drivers[8];
            int count = modload_get_all_sound_drivers(drivers, 8);
            unsigned int caps = SOUND_CAP_NONE;
            for (int i = 0; i < count; i++)
                if (drivers[i] && drivers[i]->get_caps) caps |= (unsigned int)drivers[i]->get_caps();
            regs->eax = caps;
            break;
        }

        case SYS_GFX_MODE: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (!dpy) {
                regs->eax = (unsigned int)-1;
            } else if ((int)arg1 == -1) {
                regs->eax = (unsigned int)dpy->get_mode();
            } else {
                if ((int)arg1 == 0) console_set_suspended(0);   /* set_mode clears the text screen */
                regs->eax = (unsigned int)dpy->set_mode((int)arg1);
                console_set_suspended(dpy->get_mode() != 0);
                console_text_changed();   /* the mode switch rewrote video memory */
                if ((int)arg1 == 0 && (int)regs->eax == 0)
                    syscall_flush_deferred_console();
            }
            break;
        }

        case SYS_GFX_PUTPIXEL: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->put_pixel) {
                dpy->put_pixel((int)arg1, (int)arg2, (unsigned char)arg3);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_RECT: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->fill_rect) {
                int x = (int)((short)(arg1 >> 16));
                int y = (int)((short)(arg1 & 0xFFFF));
                int w = (int)((short)(arg2 >> 16));
                int h = (int)((short)(arg2 & 0xFFFF));
                dpy->fill_rect(x, y, w, h, (unsigned char)arg3);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_CLEAR: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->clear) {
                dpy->clear((unsigned char)arg1);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_FRAMEBUF: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if ((regs->cs & 3u) != 0) {
                /* Never hand a kernel-mapped device address to user code. */
                regs->eax = 0;
            } else if (dpy && dpy->get_framebuffer) {
                regs->eax = (unsigned int)dpy->get_framebuffer();
                console_text_changed();   /* ring-0 caller may write VRAM directly */
                g_framebuffer_handed_out = 1;
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_GFX_INFO: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->get_info && arg1) {
                regs->eax = (unsigned int)dpy->get_info((cyk_display_info_t*)arg1);
                if ((regs->cs & 3u) != 0) {
                    /* User code sees only its own mapping (SYS_GFX_MAP): the
                     * picture may start inside it (a mode centred in the
                     * firmware framebuffer). */
                    int mine = g_display_owner && g_display_owner == usercmd_current_pid() &&
                               g_display_map_space == syscall_current_space();
                    unsigned int offset = (unsigned int)((cyk_display_info_t*)arg1)->framebuffer -
                                          g_display_map_physical;
                    if (!mine || offset >= g_display_map_size) offset = 0;
                    ((cyk_display_info_t*)arg1)->framebuffer =
                        (unsigned char*)(mine ? g_display_map_address + offset : 0u);
                }
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_MAP:
            regs->eax = (unsigned int)syscall_display_map(regs, (unsigned int*)arg1);
            break;

        case SYS_GFX_UNMAP:
            regs->eax = (unsigned int)syscall_display_unmap();
            break;

        case SYS_GFX_BITMAP: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->draw_bitmap_ex && arg2) {
                int x = (int)(short)(arg1 >> 16);
                int y = (int)(short)(arg1 & 0xFFFF);
                regs->eax = (unsigned int)dpy->draw_bitmap_ex(x, y, (const cyk_bitmap_t*)arg2);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_PALETTE: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            unsigned int first = arg1 >> 16;
            unsigned int count = arg1 & 0xFFFF;
            if (dpy && dpy->set_palette && arg2 && count) {
                regs->eax = (unsigned int)dpy->set_palette(
                    first, count, (const unsigned char*)arg2);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_DLOPEN: {
            const char* path = (const char*)arg1;
            char dl_path[128];
            if (syscall_user_string_valid(regs, path, 128)) {
                /* A name with a slash is a path, relative to this process's directory. */
                int has_slash = 0;
                for (const char* c = path; *c; c++) has_slash |= *c == '/';
                if (has_slash && path[0] != '/' && syscall_absolute_path(path, dl_path) == 0) path = dl_path;
                regs->eax = usercmd_dlopen(path, (int)arg2);
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_TLS_MODULE_INFO: {
            cykos_tls_module_info_t* info = (cykos_tls_module_info_t*)arg2;
            if (!info || !syscall_user_range_valid(regs, arg2, sizeof(*info)) ||
                usercmd_tls_module_info(arg1, info) != 0) {
                regs->eax = (unsigned int)-1;
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_DLSYM: {
            const char* sym = (const char*)arg2;
            if (syscall_user_string_valid(regs, sym, 128)) {
                regs->eax = usercmd_dlsym((int)arg1, sym);
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_DLCLOSE: {
            regs->eax = (unsigned int)usercmd_dlclose((int)arg1);
            break;
        }

        case SYS_MMAP: {
            regs->eax = usercmd_mmap(arg1, arg2, (int)arg3, (int)arg4);
            break;
        }

        case SYS_MMAP_ARGS: {
            const unsigned int* a = (const unsigned int*)arg1;
            regs->eax = (unsigned int)syscall_mmap(a[0], a[1], (int)a[2], (int)a[3], (int)a[4], a[5]);
            break;
        }

        case SYS_MUNMAP: {
            regs->eax = (unsigned int)usercmd_munmap(arg1, arg2);
            break;
        }

        case SYS_MPROTECT:
            regs->eax = (unsigned int)usercmd_mprotect(arg1, arg2, arg3);
            break;

        case SYS_MADVISE:
            regs->eax = (unsigned int)usercmd_madvise(arg1, arg2, arg3);
            break;

        case SYS_MEMINFO: {
            /* arg1 = unsigned int[2]: physical pages in all, free pages */
            unsigned int* out = (unsigned int*)arg1;
            if (!syscall_user_range_writable(regs, arg1, 2u * sizeof(unsigned int))) {
                regs->eax = (unsigned int)-EFAULT;
                break;
            }
            paging_memory_pages(&out[0], &out[1]);
            regs->eax = 0;
            break;
        }

        case SYS_SOCKET: case SYS_BIND: case SYS_CONNECT: case SYS_LISTEN:
        case SYS_ACCEPT: case SYS_SENDTO: case SYS_RECVFROM: case SYS_SHUTDOWN:
        case SYS_SETSOCKOPT: case SYS_GETSOCKOPT: case SYS_GETSOCKNAME:
        case SYS_GETPEERNAME: case SYS_POLL: case SYS_NET_RESOLVE:
        case SYS_SOCKETPAIR: case SYS_SENDMSG: case SYS_RECVMSG:
            syscall_socket_call(regs, syscall_num, arg1, arg2, arg3);
            break;

        case SYS_IOCTL: {
            int fd = (int)arg1;
            unsigned int request = arg2;
            int r;
            int islot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (islot >= 0 && g_fds[islot].pty) {
                unsigned int size = pty_ioctl_size(request);
                if (size && (!arg3 || !syscall_user_range_valid(regs, arg3, size))) r = -EFAULT;
                else r = pty_ioctl(g_fds[islot].pty - 1, g_fds[islot].pty_master, request, (void*)arg3,
                                   usercmd_current_pid());
            } else if (syscall_find_fd_slot(usercmd_current_pid(), fd) >= 0 || fd < 0 || fd > 2) {
                r = syscall_find_fd_slot(usercmd_current_pid(), fd) >= 0 ? -25 /* ENOTTY */
                                                                          : -9; /* EBADF */
            } else if (!g_terminal || !g_terminal->ioctl ||
                       (g_pipe_active && ((fd == 0 && pipe_has_input()) ||
                                          (fd == 1 && pipe_has_output())))) {
                /* No terminal, or the shell redirected this stream. */
                r = -25;
            } else {
                unsigned int size = 0;
                switch (request) {
                    case TERM_TCGETS: case TERM_TCSETS: case TERM_TCSETSW: case TERM_TCSETSF:
                        size = TERM_TERMIOS_SIZE; break;
                    case TERM_TIOCGWINSZ: case TERM_TIOCSWINSZ:
                        size = TERM_WINSIZE_SIZE; break;
                    case TERM_FIONREAD: case TERM_TIOCGPGRP: case TERM_TIOCSPGRP:
                        size = 4u; break;
                    default: break; /* value argument */
                }
                if (size && (!arg3 || !syscall_user_range_valid(regs, arg3, size))) {
                    r = -14; /* EFAULT */
                } else if (request == TERM_TIOCGPGRP) {
                    *(int*)arg3 = (int)usercmd_current_pid();
                    r = 0;
                } else if (request == TERM_TIOCSPGRP) {
                    r = 0;
                } else {
                    r = g_terminal->ioctl(request, (void*)arg3);
                }
            }
            regs->eax = (unsigned int)r;
            break;
        }

        case SYS_FCNTL: {
            int fd = (int)arg1;
            int cmd = (int)arg2;
            int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (slot < 0 && (fd < 0 || fd > 2)) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (cmd == 0) { /* F_DUPFD */
                if (slot < 0) { regs->eax = (unsigned int)-1; break; }
                int min_fd = (int)arg3;
                if (min_fd < 0) min_fd = 0;
                int newfd = -1;
                for (int cand = min_fd; cand < FD_NUM_LIMIT; cand++) {
                    if (syscall_find_fd_slot(usercmd_current_pid(), cand) < 0 &&
                        !(cand >= 0 && cand <= 2 && cand < min_fd)) {
                        newfd = cand;
                        break;
                    }
                }
                int dst = syscall_alloc_fd_slot();
                if (dst < 0 || newfd < 0) { regs->eax = (unsigned int)-1; break; }
                g_fds[dst] = g_fds[slot];
                g_fds[dst].fd_num = newfd;
                g_fds[dst].cloexec = 0;
                syscall_fd_add_ref(dst);
                regs->eax = (unsigned int)newfd;
            } else if (cmd == 1) { /* F_GETFD */
                regs->eax = slot >= 0 && g_fds[slot].cloexec ? 1u : 0u;
            } else if (cmd == 2) { /* F_SETFD: FD_CLOEXEC is the only flag */
                if (slot >= 0) g_fds[slot].cloexec = (arg3 & 1u) != 0;
                regs->eax = 0;
            } else if (cmd == 3) { /* F_GETFL */
                regs->eax = (slot >= 0) ? g_fds[slot].flags
                                        : (OPEN_RDWR | g_stdio_status_flags[fd]);
            } else if (cmd == 4) { /* F_SETFL */
                /* Only status flags (O_APPEND, O_NONBLOCK) change; keep the access mode. */
                if (slot >= 0) {
                    g_fds[slot].flags = (g_fds[slot].flags & OPEN_ACCMODE) |
                                        (arg3 & ~(unsigned int)OPEN_ACCMODE);
                } else {
                    g_stdio_status_flags[fd] = arg3 & OPEN_NONBLOCK;
                }
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_LISTDIR:
        case SYS_LISTDIR_FROM: {   /* arg4: index of the first entry wanted */
            char absolute_path[128];
            sys_dirent_t* out = (sys_dirent_t*)arg2;
            unsigned int max_entries = arg3;
            if (!out || max_entries == 0 || max_entries > 256u ||
                !syscall_user_string_valid(regs, (const char*)arg1, 128u) ||
                !syscall_user_range_valid(regs, arg2, max_entries * sizeof(sys_dirent_t)) ||
                syscall_absolute_path((const char*)arg1, absolute_path) != 0 ||
                permissions_check(absolute_path, CYK_PERMISSION_READ) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            g_listdir_out = out;
            g_listdir_cap = max_entries;
            g_listdir_cnt = 0;
            g_listdir_index = 0;
            g_listdir_skip = syscall_num == SYS_LISTDIR_FROM ? arg4 : 0;
            int res = vfs_list_directory(absolute_path, syscall_listdir_cb);
            unsigned int cnt = g_listdir_cnt;
            g_listdir_out = (void*)0;
            g_listdir_cap = 0;
            g_listdir_cnt = 0;
            regs->eax = (res == 0) ? cnt : (unsigned int)-1;
            break;
        }

        default: {
            // Unknown syscall
            regs->eax = (unsigned int)-1;
            break;
        }
    }
    if (syscall_num == SYS_OPEN && (int)regs->eax >= 0) {
        int slot = syscall_find_fd_slot(usercmd_current_pid(), (int)regs->eax);
        if (slot >= 0) {
            g_fds[slot].cloexec = (arg2 & OPEN_CLOEXEC) != 0;
            g_fds[slot].flags &= ~(unsigned int)(OPEN_CLOEXEC | OPEN_NOFOLLOW);
        }
    }
    /* Ctrl+C may interrupt this syscall at CPL0. Apply the pending abort to
     * the intact ring-3 return frame after the syscall body has unwound. */
    usercmd_apply_pending_app_abort(regs);
}

/* ---- error numbers --------------------------------------------------------
 * Handlers report most failures as a bare -1. For the POSIX calls below the
 * reason is worked out afterwards from the state that made the call fail, so
 * user programs see ENOENT, EACCES, EEXIST, ... instead of a guess. */

static unsigned int g_dir_entry_count;
static void syscall_count_entry(const char* name, unsigned int size, unsigned char is_dir) {
    (void)size; (void)is_dir;
    if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0) g_dir_entry_count++;
}

static int syscall_path_errno(unsigned int number, const char* user_path, unsigned int flags) {
    char path[128], parent[128];
    if (!user_path || !user_path[0]) return ENOENT;
    if (syscall_absolute_path(user_path, path) != 0) return ENAMETOOLONG;
    unsigned int length = strlen(path);
    while (length > 1 && (path[length - 1] == '/' || path[length - 1] == '\\')) path[--length] = '\0';
    unsigned int split = length;
    while (split > 0 && path[split - 1] != '/' && path[split - 1] != '\\') split--;
    if (split <= 1) { parent[0] = '/'; parent[1] = '\0'; }
    else { memcpy(parent, path, split - 1); parent[split - 1] = '\0'; }

    vfs_file_t file;
    if (strcmp(path, "/") != 0) {
        if (vfs_find_file(parent, &file) != 0) return ENOENT;
        if (!(file.attributes & 0x10)) return ENOTDIR;
        if (permissions_is_ready() && permissions_check(parent, CYK_PERMISSION_EXEC) != 0) return EACCES;
    }
    int exists = vfs_find_file(path, &file) == 0;
    int is_dir = exists && (file.attributes & 0x10);
    int ready = permissions_is_ready();
    int parent_writable = !ready || permissions_check(parent, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) == 0;

    switch (number) {
        case SYS_OPEN: {
            if ((flags & OPEN_ACCMODE) == 3 || (flags & ~OPEN_SUPPORTED) != 0) return EINVAL;
            if (syscall_alloc_fd_num(usercmd_current_pid()) < 0) return EMFILE;
            if (syscall_alloc_fd_slot() < 0) return ENFILE;
            if (!exists) return (flags & OPEN_CREAT) ? (parent_writable ? EIO : EACCES) : ENOENT;
            if ((flags & OPEN_CREAT) && (flags & OPEN_EXCL)) return EEXIST;
            if (is_dir) return EISDIR;
            unsigned int access = (flags & OPEN_ACCMODE) == OPEN_RDONLY ? CYK_PERMISSION_READ :
                (flags & OPEN_ACCMODE) == OPEN_WRONLY ? CYK_PERMISSION_WRITE :
                CYK_PERMISSION_READ | CYK_PERMISSION_WRITE;
            if (ready && permissions_check(path, access) != 0) return EACCES;
            if ((flags & OPEN_TRUNC) && (flags & OPEN_ACCMODE) == OPEN_RDONLY) return EINVAL;
            return EIO;
        }
        case SYS_UNLINK:
            if (!exists) return ENOENT;
            if (is_dir) return EISDIR;
            return parent_writable ? EIO : EACCES;
        case SYS_RMDIR:
        case SYS_CYK_RMDIR:
            if (!exists) return ENOENT;
            if (!is_dir) return ENOTDIR;
            if (strcmp(path, "/") == 0) return EBUSY;
            g_dir_entry_count = 0;
            if (vfs_list_directory(path, syscall_count_entry) == 0 && g_dir_entry_count) return ENOTEMPTY;
            return parent_writable ? EIO : EACCES;
        case SYS_MKDIR:
        case SYS_CYK_MKDIR:
            if (exists) return EEXIST;
            return parent_writable ? EIO : EACCES;
        case SYS_CHDIR:
        case SYS_CYK_CHDIR:
            if (!exists) return ENOENT;
            if (!is_dir) return ENOTDIR;
            return EACCES;
        case SYS_STAT:
            return exists ? EIO : ENOENT;
        case SYS_ACCESS:
            return exists ? EACCES : ENOENT;
        case SYS_CHMOD:
        case SYS_CHOWN:
            return exists ? EPERM : ENOENT;
        case SYS_EXECVE:
            if (!exists) return ENOENT;
            if (is_dir || (ready && permissions_check(path, CYK_PERMISSION_EXEC) != 0)) return EACCES;
            return ENOEXEC;
        default:
            return EIO;
    }
}

static int syscall_fd_errno(unsigned int number, int fd, unsigned int arg2) {
    unsigned int owner = usercmd_current_pid();
    int slot = syscall_find_fd_slot(owner, fd);
    int console = fd >= 0 && fd <= 2;
    switch (number) {
        case SYS_DUP:
            if (slot < 0 && !console) return EBADF;
            return syscall_alloc_fd_num(owner) < 0 ? EMFILE : ENFILE;
        case SYS_DUP2:
            if (slot < 0 && !console) return EBADF;
            if ((int)arg2 < 0 || (int)arg2 >= FD_NUM_LIMIT) return EBADF;
            return ENFILE;
        case SYS_LSEEK:
            if (slot < 0) return console ? ESPIPE : EBADF;
            if (g_fds[slot].pipe || g_fds[slot].sock || g_fds[slot].unix_sock || g_fds[slot].pty) return ESPIPE;
            return EINVAL;   /* bad whence or negative offset */
        case SYS_READ:
            if (slot < 0) return console ? EIO : EBADF;
            if ((g_fds[slot].flags & OPEN_ACCMODE) == OPEN_WRONLY) return EBADF;
            return EIO;
        case SYS_WRITE:
            if (slot < 0) return console ? EIO : EBADF;
            if (!g_fds[slot].pipe && !g_fds[slot].sock && !g_fds[slot].unix_sock &&
                (g_fds[slot].flags & OPEN_ACCMODE) == OPEN_RDONLY) return EBADF;
            return EIO;
        default:
            return slot < 0 && !console ? EBADF : EIO;
    }
}

static int syscall_reports_errno(unsigned int number) {
    switch (number) {
        case SYS_OPEN: case SYS_CLOSE: case SYS_READ: case SYS_WRITE: case SYS_LSEEK:
        case SYS_UNLINK: case SYS_MKDIR: case SYS_RMDIR: case SYS_CHDIR: case SYS_STAT:
        case SYS_FSTAT: case SYS_ACCESS: case SYS_CHMOD: case SYS_CHOWN: case SYS_EXECVE:
        case SYS_DUP: case SYS_DUP2: case SYS_PIPE: case SYS_GETCWD:
        case SYS_CYK_MKDIR: case SYS_CYK_RMDIR: case SYS_CYK_CHDIR:
        case SYS_SIGACTION: case SYS_SIGPROCMASK: case SYS_SIGPENDING:
        case SYS_SIGSUSPEND: case SYS_TKILL: case SYS_KILL:
            return 1;
        default:
            return 0;
    }
}

static void syscall_handler(registers_t* regs) {
    unsigned int number = regs->eax;
    unsigned int arg1 = regs->ebx, arg2 = regs->ecx;
    if (syscall_reports_errno(number) &&
        !syscall_validate_user_arguments(regs, number, arg1, arg2, regs->edx, regs->esi)) {
        regs->eax = (unsigned int)-EFAULT;
        return;
    }
    /* Run the call with interrupts enabled: long calls (console output, file
     * copies, program loading) no longer lose timer ticks or delay devices.
     * The task is not preempted meanwhile (see sched_syscall_enter); code that
     * must be atomic against interrupts disables them itself. */
    sched_syscall_enter();
    if (idt_is_ready()) __asm__ volatile("sti" ::: "memory");
    syscall_dispatch(regs);
    __asm__ volatile("cli" ::: "memory");
    sched_syscall_leave();
    syscall_exit_if_killed(regs);
    if (regs->eax != (unsigned int)-1 || !syscall_reports_errno(number)) return;
    int error;
    switch (number) {
        case SYS_OPEN: case SYS_UNLINK: case SYS_MKDIR: case SYS_RMDIR: case SYS_CHDIR:
        case SYS_STAT: case SYS_ACCESS: case SYS_CHMOD: case SYS_CHOWN: case SYS_EXECVE:
        case SYS_CYK_MKDIR: case SYS_CYK_RMDIR: case SYS_CYK_CHDIR:
            error = syscall_path_errno(number, (const char*)arg1, arg2);
            break;
        case SYS_PIPE:
            error = syscall_alloc_fd_num(usercmd_current_pid()) < 0 ? EMFILE : ENFILE;
            break;
        case SYS_GETCWD:
            error = ERANGE;
            break;
        default:
            error = syscall_fd_errno(number, (int)arg1, arg2);
            break;
    }
    regs->eax = (unsigned int)-error;
}

void syscall_init(void) {
    if (!g_fds) {
        g_fds = (fd_table_t*)calloc(MAX_FDS, sizeof(fd_table_t));
    } else {
        memset(g_fds, 0, MAX_FDS * sizeof(fd_table_t));
    }
    if (!g_deferred_console) {
        g_deferred_console = (deferred_console_char_t*)calloc(
            DEFERRED_CONSOLE_CAPACITY, sizeof(deferred_console_char_t));
    } else {
        memset(g_deferred_console, 0, DEFERRED_CONSOLE_CAPACITY * sizeof(deferred_console_char_t));
    }
    register_interrupt_handler(128, syscall_handler);
}
