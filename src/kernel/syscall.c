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
#include "filecache.h"
#include "unixsock.h"
#include "pty.h"
#include "eventpoll.h"
#include "filelock.h"
#include <stddef.h>

#include "syscall_internal.h"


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

fd_table_t* g_fds;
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

int syscall_find_fd_slot(unsigned int owner, int fd_num) {
    if (fd_num < 0) return -1;
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == owner && g_fds[i].fd_num == fd_num) {
            return i;
        }
    }
    return -1;
}

void syscall_console_alias(int* fd, int* slot) {
    if (*slot >= 0 && g_fds[*slot].device == FD_DEVICE_CONSOLE) {
        *fd = (int)g_fds[*slot].cursor;
        *slot = -1;
    }
}

/* The slot to copy for dup, dup2 and F_DUPFD of oldfd: its own, or for the
 * implicit console stdio (0-2, no slot) a new FD_DEVICE_CONSOLE slot that
 * stands for that stream, which the caller copies and then frees. -1 when
 * oldfd is not open; *temp is set when the slot is such a temporary. */
static int syscall_dup_source(unsigned int owner, int oldfd, int* temp) {
    *temp = 0;
    int slot = syscall_find_fd_slot(owner, oldfd);
    if (slot >= 0 || oldfd < 0 || oldfd > 2) return slot;
    slot = syscall_alloc_fd_slot();
    if (slot < 0) return -1;
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
    g_fds[slot].in_use = 1;
    g_fds[slot].owner = owner;
    g_fds[slot].fd_num = -1; /* found by no lookup */
    g_fds[slot].flags = OPEN_RDWR;
    g_fds[slot].device = FD_DEVICE_CONSOLE;
    g_fds[slot].cursor = (unsigned int)oldfd;
    *temp = 1;
    return slot;
}

/* Ends a temporary from syscall_dup_source (its copies keep their own refs). */
static void syscall_dup_source_done(int slot, int temp) {
    if (temp) syscall_close_fd_slot(slot);
}

int syscall_alloc_fd_slot(void) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (!g_fds[i].in_use) return i;
    }
    return -1;
}

int syscall_alloc_fd_num(unsigned int owner) {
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

void syscall_close_fd_slot(int slot) {
    if (slot < 0 || slot >= MAX_FDS || !g_fds[slot].in_use) return;
    if (g_fds[slot].offset && --g_fds[slot].offset->refs == 0) {
        filelock_release_flock((unsigned int)g_fds[slot].offset);   /* the last copy */
        free(g_fds[slot].offset);
    }
    g_fds[slot].offset = (fd_offset_t*)0;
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
    if (g_fds[slot].evfd) eventfd_unref(g_fds[slot].evfd);
    if (g_fds[slot].epoll) epoll_unref(g_fds[slot].epoll);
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
    /* Closing any descriptor of a file drops the process's locks on it. */
    if (!g_fds[slot].pipe && !g_fds[slot].sock && !g_fds[slot].shm && !g_fds[slot].evfd &&
        !g_fds[slot].epoll && !g_fds[slot].device && g_fds[slot].owner != INFLIGHT_OWNER)
        filelock_release(g_fds[slot].path, g_fds[slot].owner);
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
            g_fds[i].pty || g_fds[i].evfd || g_fds[i].epoll) continue;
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

/* Gives descriptor `slot` its own open file description record, which its
 * copies then share. Regular files and shm objects get one when opened
 * (`positioned`: it holds their offset); other descriptors get one when they
 * are first copied (syscall_fd_share). Without memory the descriptor keeps a
 * private offset in `cursor` and its copies do not share status flags. */
static void syscall_fd_offset_create(int slot, int positioned) {
    fd_offset_t* offset = (fd_offset_t*)kmalloc(sizeof(fd_offset_t));
    if (offset) {
        offset->refs = 1u;
        offset->value = g_fds[slot].cursor;
        offset->positioned = positioned ? 1u : 0u;
    }
    g_fds[slot].offset = offset;
}

/* Called on a descriptor before it is copied, so that the copy joins its
 * open file description. */
void syscall_fd_share(int slot) {
    if (!g_fds[slot].offset) syscall_fd_offset_create(slot, 0);
}

/* fcntl(F_SETFL) changes the status flags of the open file description,
 * so every descriptor that shares it sees them. */
#define OPEN_STATUS_SETTABLE (OPEN_APPEND | OPEN_NONBLOCK)
static void syscall_set_status_flags(int slot, unsigned int flags) {
    fd_offset_t* description = g_fds[slot].offset;
    for (int i = 0; i < MAX_FDS; i++) {
        if (!g_fds[i].in_use || (i != slot && (!description || g_fds[i].offset != description))) continue;
        g_fds[i].flags = (g_fds[i].flags & ~(unsigned int)OPEN_STATUS_SETTABLE) | (flags & OPEN_STATUS_SETTABLE);
    }
}

void syscall_fd_add_ref(int slot) {
    if (g_fds[slot].offset) g_fds[slot].offset->refs++;
    if (g_fds[slot].pipe) {
        if (g_fds[slot].pipe_write) g_fds[slot].pipe->writers++;
        else g_fds[slot].pipe->readers++;
    }
    if (g_fds[slot].sock) sock_ref(g_fds[slot].sock - 1);
    if (g_fds[slot].device == FD_DEVICE_INPUT) input_ref(g_fds[slot].cursor);
    if (g_fds[slot].shm) shm_ref(g_fds[slot].shm - 1);
    if (g_fds[slot].unix_sock) unix_ref(g_fds[slot].unix_sock - 1);
    if (g_fds[slot].pty) pty_ref(g_fds[slot].pty - 1, g_fds[slot].pty_master);
    if (g_fds[slot].evfd) eventfd_ref(g_fds[slot].evfd);
    if (g_fds[slot].epoll) epoll_ref(g_fds[slot].epoll);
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
void syscall_close_cloexec_fds(unsigned int pid) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == pid && g_fds[i].cloexec) syscall_close_fd_slot(i);
    }
}

void syscall_clone_process_fds(unsigned int parent_pid, unsigned int child_pid) {
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == parent_pid) {
            int dst = syscall_alloc_fd_slot();
            if (dst < 0) break;
            syscall_fd_share(i);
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
int g_framebuffer_handed_out;

/* Ends the current forked task: its descriptors, screen ownership and
 * address space go with it. */
void syscall_exit_current_task(int exit_code) {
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

void syscall_print_hex(unsigned int value) {
    static const char digits[] = "0123456789ABCDEF";
    char text[11] = "0x00000000";
    for (unsigned int i = 0; i < 8u; i++) text[2 + i] = digits[(value >> ((7u - i) * 4u)) & 0xFu];
    print_string(text);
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
typedef struct {
    unsigned int pid;      /* 0: free */
    char path[VFS_PATH_MAX];
} cwd_record_t;
/* One record per task slot, from page frames on first use. */
static cwd_record_t* g_cwds;
static unsigned int g_cwd_count;

static cwd_record_t* syscall_cwd_record(unsigned int pid, int create) {
    if (!pid) return (cwd_record_t*)0;
    if (!g_cwds) {
        if (!create) return (cwd_record_t*)0;
        unsigned int count = sched_task_capacity();
        g_cwds = (cwd_record_t*)paging_alloc_kernel_pages((count * sizeof(cwd_record_t) + 4095u) / 4096u);
        if (!g_cwds) return (cwd_record_t*)0;
        g_cwd_count = count;
    }
    cwd_record_t* free_record = (cwd_record_t*)0;
    for (unsigned int i = 0; i < g_cwd_count; i++) {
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

void syscall_copy_cwd(unsigned int parent, unsigned int child) {
    cwd_record_t* from = syscall_cwd_record(parent, 0);
    if (!from) return;   /* the child also falls back to the shell's directory */
    char path[VFS_PATH_MAX];
    memcpy(path, from->path, sizeof(path));
    cwd_record_t* to = syscall_cwd_record(child, 1);
    if (to) memcpy(to->path, path, sizeof(path));
}

/* Resolves "." and ".." and repeated separators in an absolute path,
 * keeping the case of the names. */
static int syscall_normalize_path(const char* path, char output[VFS_PATH_MAX]) {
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
        if (out + separator + n >= VFS_PATH_MAX) return -1;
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
    filelock_release(0, owner);
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == owner) {
            syscall_close_fd_slot(i);
        }
    }
}

/* User paths may be longer than the kernel form (VFS_PATH_MAX) as long as
 * they shrink to fit once "." and ".." are resolved, as compiler search paths
 * such as /usr/lib/gcc/<target>/<ver>/../../../../include/... do. */
#define SYSCALL_USER_PATH_MAX (2u * VFS_PATH_MAX)

int syscall_absolute_path(const char* path, char output[VFS_PATH_MAX]) {
    if (!path || !path[0]) return -1;
    /* Bound the scan so a malformed path cannot run into unrelated memory. */
    unsigned int length = 0;
    while (length < SYSCALL_USER_PATH_MAX && path[length]) length++;
    if (length == SYSCALL_USER_PATH_MAX) return -1;
    if (path[0] == '/' || path[0] == '\\') {
        if (length < VFS_PATH_MAX) {
            memcpy(output, path, length + 1);
            return 0;
        }
        return syscall_normalize_path(path, output);
    }

    char cwd[VFS_PATH_MAX];
    int cwd_length = syscall_getcwd_of(usercmd_current_pid(), cwd, sizeof(cwd));
    if (cwd_length < 0) return -1;
    unsigned int separator = cwd_length > 1 ? 1 : 0;
    if ((unsigned int)cwd_length + separator + length < VFS_PATH_MAX) {
        memcpy(output, cwd, (unsigned int)cwd_length);
        unsigned int offset = (unsigned int)cwd_length;
        if (separator) output[offset++] = '/';
        memcpy(output + offset, path, length + 1);
        return 0;
    }
    char joined[VFS_PATH_MAX + SYSCALL_USER_PATH_MAX + 1];
    memcpy(joined, cwd, (unsigned int)cwd_length);
    unsigned int offset = (unsigned int)cwd_length;
    if (separator) joined[offset++] = '/';
    memcpy(joined + offset, path, length + 1);
    return syscall_normalize_path(joined, output);
}

/* A path naming a directory, where POSIX allows trailing slashes
 * (mkdir("a/b/")): the absolute path without them. */
static int syscall_dir_path(const char* path, char output[VFS_PATH_MAX]) {
    if (syscall_absolute_path(path, output) != 0) return -1;
    unsigned int length = strlen(output);
    while (length > 1 && (output[length - 1] == '/' || output[length - 1] == '\\')) output[--length] = '\0';
    return 0;
}

int syscall_user_range_valid(const registers_t* regs,
                                    unsigned int address,
                                    unsigned int length) {
    if ((regs->cs & 3u) == 0) return 1; /* Legacy kernel-mode callers. */
    return paging_user_range_valid(address, length);
}

/* For buffers the kernel writes: read-only pages (mprotect) fail here with
 * EFAULT instead of faulting in the kernel. */
int syscall_user_range_writable(const registers_t* regs,
                                       unsigned int address,
                                       unsigned int length) {
    if ((regs->cs & 3u) == 0) return 1;
    return paging_user_range_writable(address, length);
}

int syscall_user_string_valid(const registers_t* regs,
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
            return a2 <= VFS_PATH_MAX && (!a2 || syscall_user_range_writable(regs, a1, a2));
        case SYS_GETCWD:
            /* Linux getcwd callers may pass buffers larger than CykOS
               paths can be (VFS_PATH_MAX, 4096 on Linux). GCC's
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
        case SYS_EPOLL_CTL:
            return (int)a2 == EPOLL_OP_DEL || syscall_user_range_valid(regs, a4, 12u);
        case SYS_EPOLL_WAIT:
            return (int)a3 <= 0 || ((unsigned int)a3 <= 0x100000u &&
                                    syscall_user_range_writable(regs, a2, (unsigned int)a3 * 12u));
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

/* ---- Shared memory descriptors (shm.c) ---- */
#define SYS_MFD_CLOEXEC 1u   /* libc applies it with F_SETFD */
#define SYS_MFD_ALLOW_SEALING 2u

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
    syscall_fd_offset_create(slot, 1);
    return fd_num;
}

/* ---- eventfd and epoll descriptors (eventpoll.c) ---- */

static int syscall_install_event_fd(eventfd_t* evfd, epoll_t* ep, unsigned int flags) {
    int slot = syscall_alloc_fd_slot();
    int fd_num = syscall_alloc_fd_num(usercmd_current_pid());
    if (slot < 0 || fd_num < 0) {
        if (evfd) eventfd_unref(evfd);
        if (ep) epoll_unref(ep);
        return -EMFILE;
    }
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
    g_fds[slot].in_use = 1;
    g_fds[slot].fd_num = fd_num;
    g_fds[slot].flags = OPEN_RDWR | (flags & EVFD_NONBLOCK ? OPEN_NONBLOCK : 0u);
    g_fds[slot].owner = usercmd_current_pid();
    g_fds[slot].cloexec = (flags & EVFD_CLOEXEC) != 0;
    g_fds[slot].evfd = evfd;
    g_fds[slot].epoll = ep;
    memcpy(g_fds[slot].path, evfd ? "anon_inode:[eventfd]" : "anon_inode:[eventpoll]",
           evfd ? sizeof("anon_inode:[eventfd]") : sizeof("anon_inode:[eventpoll]"));
    return fd_num;
}


/* fcntl F_GETLK (5), F_SETLK (6) and F_SETLKW (7) on regular files: POSIX
 * record locks (filelock.c). `address` is the user's struct flock: short
 * l_type, short l_whence, off_t l_start, off_t l_len, pid_t l_pid. */
static int syscall_fcntl_lock(const registers_t* regs, int slot, int cmd, unsigned int address) {
    if (slot < 0) return -EBADF;
    fd_table_t* f = &g_fds[slot];
    if (f->pipe || f->sock || f->unix_sock || f->pty || f->evfd || f->epoll || f->shm || f->device)
        return -EINVAL;
    if (!address || !syscall_user_range_writable(regs, address, 16u)) return -EFAULT;
    short type, whence;
    int start, length;
    memcpy(&type, (const void*)address, 2);
    memcpy(&whence, (const void*)(address + 2u), 2);
    memcpy(&start, (const void*)(address + 4u), 4);
    memcpy(&length, (const void*)(address + 8u), 4);
    if (type != FILELOCK_READ && type != FILELOCK_WRITE && type != FILELOCK_UNLOCK) return -EINVAL;

    long long base = 0;
    if (whence == 1) base = fd_pos(f);
    else if (whence == 2) base = f->entry.size;
    else if (whence != 0) return -EINVAL;
    long long first = base + start, last;
    if (length > 0) {
        last = first + length - 1;
    } else if (length < 0) {
        last = first - 1;
        first += length;
    } else {
        last = 0xFFFFFFFFll;                    /* to the end of the file, however long */
    }
    if (first < 0 || last < first) return -EINVAL;
    if (last > 0xFFFFFFFFll) last = 0xFFFFFFFFll;

    filelock_range_t want = { type, (unsigned int)first, (unsigned int)last, usercmd_current_pid(), FILELOCK_POSIX };
    if (cmd == 5) {
        filelock_range_t held;
        if (type == FILELOCK_UNLOCK) return -EINVAL;
        short out_type = FILELOCK_UNLOCK, out_whence = 0;
        int out_start = start, out_length = length, out_pid = 0;
        if (filelock_test(f->path, &want, &held)) {
            out_type = (short)held.type;
            out_start = (int)held.start;
            out_length = held.end == 0xFFFFFFFFu ? 0 : (int)(held.end - held.start + 1u);
            out_pid = (int)held.pid;
        } else {
            out_whence = whence;
        }
        memcpy((void*)address, &out_type, 2);
        memcpy((void*)(address + 2u), &out_whence, 2);
        memcpy((void*)(address + 4u), &out_start, 4);
        memcpy((void*)(address + 8u), &out_length, 4);
        memcpy((void*)(address + 12u), &out_pid, 4);
        return 0;
    }
    /* A read lock needs a descriptor open for reading, a write lock one
     * open for writing. */
    unsigned int mode = f->flags & OPEN_ACCMODE;
    if ((type == FILELOCK_READ && mode == OPEN_WRONLY) ||
        (type == FILELOCK_WRITE && mode == OPEN_RDONLY)) return -EBADF;
    for (;;) {
        int r = filelock_set(f->path, &want);
        if (r != -EAGAIN || cmd == 6) return r;
        if (usercmd_wait_interrupted()) return -EINTR;
        asm volatile("sti" ::: "memory");
        sched_sleep_ms(1u);
        asm volatile("cli" ::: "memory");
        /* Another thread may have closed the descriptor meanwhile. */
        if (!g_fds[slot].in_use || g_fds[slot].owner != want.pid) return -EBADF;
    }
}

/* flock(2): a whole-file lock owned by the descriptor's open file
 * description (filelock.c), on regular files and shared memory objects. */
#define FLOCK_SH 1
#define FLOCK_EX 2
#define FLOCK_NB 4
#define FLOCK_UN 8
static int syscall_flock(int slot, unsigned int operation) {
    if (slot < 0) return -EBADF;
    fd_table_t* f = &g_fds[slot];
    if (f->pipe || f->sock || f->unix_sock || f->pty || f->evfd || f->epoll || f->device)
        return -EINVAL;                       /* locks name files by path; these have none */
    if (!f->offset) return -ENOLCK;           /* opened while the heap was full */
    unsigned int kind = operation & ~(unsigned int)FLOCK_NB;
    int type = kind == FLOCK_SH ? FILELOCK_READ : kind == FLOCK_EX ? FILELOCK_WRITE
             : kind == FLOCK_UN ? FILELOCK_UNLOCK : -1;
    if (type < 0) return -EINVAL;
    fd_offset_t* description = f->offset;
    filelock_range_t want = { type, 0u, 0xFFFFFFFFu, (unsigned int)description, FILELOCK_FLOCK };
    for (;;) {
        int r = filelock_set(g_fds[slot].path, &want);
        if (r != -EAGAIN || (operation & FLOCK_NB)) return r;
        if (usercmd_wait_interrupted()) return -EINTR;
        asm volatile("sti" ::: "memory");
        sched_sleep_ms(1u);
        asm volatile("cli" ::: "memory");
        /* Another thread may have closed the descriptor meanwhile. */
        if (!g_fds[slot].in_use || g_fds[slot].offset != description) return -EBADF;
    }
}

/* read(2)/write(2) on an eventfd, waiting while the counter cannot change. */
static int syscall_eventfd_io(fd_table_t* f, void* buf, unsigned int count, int writing) {
    int nonblock = (f->flags & OPEN_NONBLOCK) != 0;
    for (;;) {
        int r = writing ? eventfd_write(f->evfd, buf, count) : eventfd_read(f->evfd, buf, count);
        if (r != -EAGAIN || nonblock) return r;
        if (usercmd_wait_interrupted()) return -EINTR;
        asm volatile("sti" ::: "memory");
        sched_sleep_ms(1u);
        asm volatile("cli" ::: "memory");
    }
}

static epoll_t* syscall_fd_epoll(int fd) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    return slot >= 0 ? g_fds[slot].epoll : 0;
}

static int syscall_epoll_ctl(int epfd, int op, int fd, const unsigned char* event) {
    epoll_t* ep = syscall_fd_epoll(epfd);
    if (!ep) return syscall_find_fd_slot(usercmd_current_pid(), epfd) < 0 ? -EBADF : -EINVAL;
    if (fd == epfd) return -EINVAL;
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    syscall_console_alias(&fd, &slot);
    if (slot < 0 && (fd < 0 || fd > 2)) return -EBADF;
    if (slot >= 0 && g_fds[slot].epoll) return -EINVAL;   /* no nested sets (see syscall_epoll_pending) */
    if (slot >= 0 && !g_fds[slot].pipe && !g_fds[slot].sock && !g_fds[slot].unix_sock &&
        !g_fds[slot].pty && !g_fds[slot].evfd && g_fds[slot].device != FD_DEVICE_INPUT) {
        return -EPERM;   /* regular files are always ready: Linux refuses them too */
    }
    unsigned int events = 0, lo = 0, hi = 0;
    if (op != EPOLL_OP_DEL) {
        memcpy(&events, event, 4);
        memcpy(&lo, event + 4, 4);
        memcpy(&hi, event + 8, 4);
    }
    return epoll_control(ep, op, fd, events, lo, hi);
}

static int syscall_epoll_wait(int epfd, unsigned char* events, int max, int timeout) {
    epoll_t* ep = syscall_fd_epoll(epfd);
    if (!ep) return syscall_find_fd_slot(usercmd_current_pid(), epfd) < 0 ? -EBADF : -EINVAL;
    if (max <= 0) return -EINVAL;
    unsigned int start = idt_get_millis();
    for (;;) {
        net_poll();
        int n = epoll_collect(ep, events, max, syscall_fd_poll);
        if (n || timeout == 0) return n;
        if (timeout > 0 && idt_get_millis() - start >= (unsigned int)timeout) return 0;
        if (usercmd_wait_interrupted()) return -EINTR;
        asm volatile("sti" ::: "memory");
        sched_sleep_ms(1u);
        asm volatile("cli" ::: "memory");
        /* The set may have been closed by another thread meanwhile. */
        if (syscall_fd_epoll(epfd) != ep) return -EBADF;
    }
}

/* write(2) on a shared memory object: it grows to hold the data. */
static int syscall_shm_write(fd_table_t* f, const void* buffer, unsigned int count) {
    if ((f->flags & OPEN_ACCMODE) == OPEN_RDONLY) return -EBADF;
    int id = f->shm - 1;
    int seals = shm_get_seals(id);
    if (seals > 0 && (seals & (int)SHM_SEAL_WRITE)) return -EPERM;   /* before it grows */
    if (f->flags & OPEN_APPEND) fd_set_pos(f, shm_size(id));
    unsigned int pos = fd_pos(f);
    if (count > 0xFFFFFFFFu - pos) return -EFBIG;
    if (pos + count > shm_size(id)) {
        int r = shm_truncate(id, pos + count);
        if (r < 0) return r;
    }
    int wrote = shm_write(id, pos, buffer, count);
    if (wrote > 0) fd_set_pos(f, pos + (unsigned int)wrote);
    return wrote;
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
    vfs_writeback_poll();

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
            char absolute_path[VFS_PATH_MAX];
            int is_write = syscall_num == SYS_VFS_WRITE_FILE;
            unsigned int limit = arg3;
            int result = -1;
            if (limit <= SYS_FILE_IO_LIMIT &&
                syscall_user_string_valid(regs, (const char*)arg1, SYSCALL_USER_PATH_MAX) &&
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

        case SYS_EXIT: case SYS_THREAD_CREATE: case SYS_THREAD_EXIT: case SYS_FUTEX:
        case SYS_GETTID: case SYS_FORK: case SYS_EXECVE: case SYS_WAITPID:
        case SYS_WAIT: case SYS_GET_TICKS_MS: case SYS_SLEEP: case SYS_MSLEEP:
        case SYS_YIELD: case SYS_GETUID: case SYS_GETGID: case SYS_GETPPID:
        case SYS_GETPID: case SYS_UMASK: case SYS_SETUID: case SYS_SETGID:
        case SYS_TIME: case SYS_GETTIMEOFDAY: case SYS_CLOCK_GETTIME: case SYS_GETRANDOM:
        case SYS_REBOOT:
            syscall_process_call(regs, syscall_num, arg1, arg2, arg3);
            break;

        case SYS_SIGACTION: case SYS_SIGPROCMASK: case SYS_SIGPENDING:
        case SYS_SIGSUSPEND: case SYS_SIGRETURN: case SYS_TKILL: case SYS_KILL:
            syscall_signal_call(regs, syscall_num, arg1, arg2, arg3);
            break;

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
            syscall_console_alias(&fd, &slot);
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
            if (slot >= 0 && (g_fds[slot].evfd || g_fds[slot].epoll)) {
                regs->eax = (unsigned int)(g_fds[slot].epoll ? -EINVAL
                    : syscall_eventfd_io(&g_fds[slot], (void*)buf, (unsigned int)count, 1));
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
                if (file->flags & OPEN_APPEND) fd_set_pos(file, file->entry.size);
                unsigned int pos = fd_pos(file);
                if (vfs_can_write_at(&file->entry)) {
                    /* In-place write: cost proportional to the data written. */
                    if (pos > 0xFFFFFFFFu - arg3) {
                        regs->eax = (unsigned int)-1;
                        break;
                    }
                    int written = vfs_write_at(&file->entry, pos, buf, arg3);
                    if (written > 0) {
                        file->written = 1;
                        pos += (unsigned int)written;
                        fd_set_pos(file, pos);
                        if (pos > file->entry.size) file->entry.size = pos;
                    }
                    regs->eax = (unsigned int)(written >= 0 ? written : -1);
                    break;
                }
                /* Fallback for filesystems without write_at: rewrite the file. */
                if (arg3 > SYS_FILE_IO_LIMIT || pos > SYS_FILE_IO_LIMIT - arg3) {
                    regs->eax = (unsigned int)-1;
                    break;
                }

                unsigned int new_size = file->entry.size;
                if (new_size < pos + arg3) new_size = pos + arg3;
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
                memcpy(contents + pos, buf, arg3);
                int result = vfs_write_file(file->path, contents, new_size);
                free(contents);
                if (result == 0 && vfs_find_file(file->path, &file->entry) == 0) {
                    fd_set_pos(file, pos + arg3);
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
            syscall_console_alias(&fd, &rslot);
            if (rslot >= 0 && g_fds[rslot].device == FD_DEVICE_INPUT) {
                regs->eax = (unsigned int)input_read(g_fds[rslot].cursor, buf, (unsigned int)count,
                                                     (g_fds[rslot].flags & OPEN_NONBLOCK) != 0);
                break;
            }
            if (rslot >= 0 && (g_fds[rslot].evfd || g_fds[rslot].epoll)) {
                regs->eax = (unsigned int)(g_fds[rslot].epoll ? -EINVAL
                    : syscall_eventfd_io(&g_fds[rslot], buf, (unsigned int)count, 0));
                break;
            }
            if (rslot >= 0 && g_fds[rslot].shm) {
                fd_table_t* f = &g_fds[rslot];
                int got = (f->flags & OPEN_ACCMODE) == OPEN_WRONLY ? -EBADF
                        : shm_read(f->shm - 1, fd_pos(f), buf, (unsigned int)count);
                if (got > 0) fd_set_pos(f, fd_pos(f) + (unsigned int)got);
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
                    unsigned int pos = fd_pos(&g_fds[rslot]);
                    int bytes = vfs_read_at(&g_fds[rslot].entry, pos, buf, count);
                    if (bytes > 0) fd_set_pos(&g_fds[rslot], pos + (unsigned int)bytes);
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
            char absolute_path[VFS_PATH_MAX];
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
                syscall_fd_offset_create(found_fd, 1);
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
            int temp;
            int src = syscall_dup_source(owner, oldfd, &temp);
            if (src < 0) { regs->eax = (unsigned int)-1; break; }
            int dst = syscall_alloc_fd_slot();
            int newfd = syscall_alloc_fd_num(owner);
            if (dst < 0 || newfd < 0) {
                syscall_dup_source_done(src, temp);
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_fd_share(src);
            g_fds[dst] = g_fds[src];
            g_fds[dst].fd_num = newfd;
            g_fds[dst].cloexec = 0;
            syscall_fd_add_ref(dst);
            syscall_dup_source_done(src, temp);
            regs->eax = (unsigned int)newfd;
            break;
        }

        case SYS_DUP2: {
            int oldfd = (int)arg1;
            int newfd = (int)arg2;
            if (newfd < 0 || newfd >= FD_NUM_LIMIT) { regs->eax = (unsigned int)-1; break; }
            unsigned int owner = usercmd_current_pid();
            if (oldfd == newfd && oldfd >= 0 && oldfd <= 2 && syscall_find_fd_slot(owner, oldfd) < 0) {
                regs->eax = (unsigned int)newfd; /* the console stream onto itself */
                break;
            }
            int temp;
            int src = syscall_dup_source(owner, oldfd, &temp);
            if (src < 0) { regs->eax = (unsigned int)-1; break; }
            if (oldfd == newfd) { regs->eax = (unsigned int)newfd; break; }
            int existing = syscall_find_fd_slot(owner, newfd);
            if (existing >= 0) syscall_close_fd_slot(existing);
            int dst = syscall_alloc_fd_slot();
            if (dst < 0) {
                syscall_dup_source_done(src, temp);
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_fd_share(src);
            g_fds[dst] = g_fds[src];
            g_fds[dst].fd_num = newfd;
            g_fds[dst].cloexec = 0;
            syscall_fd_add_ref(dst);
            syscall_dup_source_done(src, temp);
            regs->eax = (unsigned int)newfd;
            break;
        }

        case SYS_BRK: case SYS_SBRK: case SYS_DLOPEN: case SYS_TLS_MODULE_INFO:
        case SYS_DLSYM: case SYS_DLCLOSE: case SYS_DL_INIT_NEXT: case SYS_MMAP:
        case SYS_MMAP_ARGS: case SYS_MUNMAP: case SYS_MPROTECT: case SYS_MADVISE:
        case SYS_MEMINFO:
            syscall_memory_call(regs, syscall_num, arg1, arg2, arg3);
            break;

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

        case SYS_FAT_READ: {
            // arg1 = filename, arg2 = buffer, arg3 = max_bytes
            char absolute_path[VFS_PATH_MAX];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                permissions_check(absolute_path, CYK_PERMISSION_READ) == 0
                ? vfs_read_file_by_name(absolute_path, (void*)arg2, arg3) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_FAT_WRITE: {
            // arg1 = filename, arg2 = data, arg3 = size
            char absolute_path[VFS_PATH_MAX];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                (permissions_check(absolute_path, CYK_PERMISSION_WRITE) == 0 ||
                 vfs_find_file(absolute_path, &(vfs_file_t){0}) != 0)
                ? vfs_write_file(absolute_path, (const void*)arg2, arg3) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_FAT_DELETE: {
            // arg1 = filename
            char absolute_path[VFS_PATH_MAX];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0
                ? vfs_delete_file(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_MKDIR:
        case SYS_CYK_MKDIR: {
            // arg1 = path
            char absolute_path[VFS_PATH_MAX];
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
            char absolute_path[VFS_PATH_MAX];
            int res = syscall_dir_path((const char*)arg1, absolute_path) == 0
                ? vfs_rmdir(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CHDIR:
        case SYS_CYK_CHDIR: {
            // arg1 = path
            char absolute_path[VFS_PATH_MAX];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                permissions_check(absolute_path, CYK_PERMISSION_EXEC) == 0 ? 0 : -1;
            unsigned int pid = usercmd_current_pid();
            if (res == 0 && !pid) {
                res = vfs_chdir(absolute_path);   /* CykShell or the kernel */
            } else if (res == 0) {
                char normalized[VFS_PATH_MAX];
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
            char absolute_path[VFS_PATH_MAX];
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
            } else if ((arg2 & ~(SYS_MFD_CLOEXEC | SYS_MFD_ALLOW_SEALING)) != 0) {
                regs->eax = (unsigned int)-EINVAL;
            } else {
                int r = shm_create_anonymous(0, &id);
                if (r >= 0 && (arg2 & SYS_MFD_ALLOW_SEALING)) shm_allow_sealing(id);
                regs->eax = (unsigned int)(r < 0 ? r
                    : syscall_install_shm_fd(slot, fd_num, id, OPEN_RDWR, "/DEV/SHM/(MEMFD)"));
            }
            break;
        }

        case SYS_EVENTFD2:
            regs->eax = (unsigned int)((arg2 & ~(EVFD_SEMAPHORE | EVFD_NONBLOCK | EVFD_CLOEXEC))
                ? -EINVAL : syscall_install_event_fd(eventfd_create(arg1, arg2 & EVFD_SEMAPHORE), 0, arg2));
            break;
        case SYS_EPOLL_CREATE:
        case SYS_EPOLL_CREATE1:
            if (syscall_num == SYS_EPOLL_CREATE ? (int)arg1 <= 0 : (arg1 & ~EVFD_CLOEXEC) != 0) {
                regs->eax = (unsigned int)-EINVAL;
            } else {
                epoll_t* ep = epoll_create();
                regs->eax = (unsigned int)(ep ? syscall_install_event_fd(0, ep,
                    syscall_num == SYS_EPOLL_CREATE1 ? arg1 : 0u) : -ENOMEM);
            }
            break;
        case SYS_EPOLL_CTL:
            regs->eax = (unsigned int)syscall_epoll_ctl((int)arg1, (int)arg2, (int)arg3,
                                                        (const unsigned char*)regs->esi);
            break;
        case SYS_EPOLL_WAIT:
            regs->eax = (unsigned int)syscall_epoll_wait((int)arg1, (unsigned char*)arg2, (int)arg3,
                                                         (int)regs->esi);
            break;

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
            char path[VFS_PATH_MAX];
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
            char from[VFS_PATH_MAX], to[VFS_PATH_MAX];
            if (syscall_absolute_path((const char*)arg1, from) != 0 ||
                syscall_absolute_path((const char*)arg2, to) != 0) {
                regs->eax = (unsigned int)-2;   /* -ENOENT */
                break;
            }
            int result = vfs_rename(from, to);
            if (result == 0) {
                syscall_rename_open_paths(from, to);
                filelock_rename(from, to);
            }
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_STAT: {
            char absolute_path[VFS_PATH_MAX];
            const char* path = absolute_path;
            unsigned int* statbuf = (unsigned int*)arg2;
            if (!statbuf || syscall_absolute_path((const char*)arg1, absolute_path) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            /* A bound AF_UNIX socket's name is not a file, but it exists
             * while bound: report it as a socket. */
            if (syscall_unix_bound(absolute_path)) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[3] = 0140777;   /* S_IFSOCK */
                statbuf[4] = 1;
                statbuf[8] = 512;
                regs->eax = 0;
                break;
            }
            if (permissions_check(absolute_path, 0) != 0) {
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
            char absolute_path[VFS_PATH_MAX];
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

        case SYS_STATFS: {
            /* Every path is on the root volume: the file only has to exist. */
            int r;
            char absolute_path[VFS_PATH_MAX];
            vfs_file_t file;
            vfs_space_t space;
            if (!syscall_user_range_writable(regs, arg3, sizeof(cyk_statfs_t))) {
                r = -EFAULT;
            } else if (arg1) {
                if (!syscall_user_string_valid(regs, (const char*)arg1, SYSCALL_USER_PATH_MAX)) r = -EFAULT;
                else if (syscall_absolute_path((const char*)arg1, absolute_path) != 0) r = -ENAMETOOLONG;
                else if (strcmp(absolute_path, "/") != 0 && vfs_find_file(absolute_path, &file) != 0) r = -ENOENT;
                else r = 0;
            } else {
                int fd = (int)arg2;
                int fslot = syscall_find_fd_slot(usercmd_current_pid(), fd);
                r = fslot >= 0 || (fd >= 0 && fd <= 2) ? 0 : -EBADF;
            }
            if (r == 0) r = vfs_statfs(&space);
            if (r == 0) {
                cyk_statfs_t* out = (cyk_statfs_t*)arg3;
                memset(out, 0, sizeof(*out));
                out->block_size = space.block_size;
                out->blocks = space.blocks;
                out->free_blocks = space.free_blocks;
                out->available = space.available;
                out->files = space.files;
                out->free_files = space.free_files;
                out->name_max = space.name_max;
                out->flags = space.read_only ? CYK_STATFS_READ_ONLY : 0u;
            }
            regs->eax = (unsigned int)r;
            break;
        }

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
            syscall_console_alias(&fd, &fslot);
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
            if (!g_fds[fslot].evfd && !g_fds[fslot].epoll) {
                /* Another descriptor of the file may have changed its size. */
                vfs_file_t fresh;
                if (vfs_find_file(g_fds[fslot].path, &fresh) == 0) g_fds[fslot].entry = fresh;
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
            syscall_console_alias(&fd, &lslot);
            if (lslot >= 0 && g_fds[lslot].device) {
                regs->eax = 0;
                break;
            }
            if (lslot < 0 || g_fds[lslot].pipe || g_fds[lslot].sock || g_fds[lslot].unix_sock || g_fds[lslot].pty) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if ((int)arg3 == 0) base = 0;
            else if ((int)arg3 == 1) base = fd_pos(&g_fds[lslot]);
            else if ((int)arg3 == 2) {
                /* Another descriptor of the file may have grown it. */
                vfs_file_t fresh;
                if (!g_fds[lslot].shm && !g_fds[lslot].evfd && !g_fds[lslot].epoll &&
                    vfs_find_file(g_fds[lslot].path, &fresh) == 0)
                    g_fds[lslot].entry = fresh;
                base = g_fds[lslot].shm ? shm_size(g_fds[lslot].shm - 1) : g_fds[lslot].entry.size;
            } else {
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
            fd_set_pos(&g_fds[lslot], next);
            regs->eax = next;
            break;
        }

        case SYS_SOUND_TONE: case SYS_SOUND_CHIME: case SYS_SOUND_SET_VOLUME: case SYS_SOUND_PLAY_SAMPLE:
        case SYS_SOUND_STOP: case SYS_SOUND_STREAM_OPEN: case SYS_SOUND_STREAM_WRITE: case SYS_SOUND_STREAM_QUEUED:
        case SYS_SOUND_STREAM_CLOSE: case SYS_SOUND_SPEAKER: case SYS_SOUND_GET_CAPS:
            syscall_sound_call(regs, syscall_num, arg1, arg2, arg3);
            break;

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

        case SYS_GFX_MODE: case SYS_GFX_PUTPIXEL: case SYS_GFX_RECT: case SYS_GFX_CLEAR:
        case SYS_GFX_FRAMEBUF: case SYS_GFX_INFO: case SYS_GFX_MAP: case SYS_GFX_UNMAP:
        case SYS_GFX_BITMAP: case SYS_GFX_PALETTE:
            syscall_display_call(regs, syscall_num, arg1, arg2, arg3);
            break;

        case SYS_SOCKET: case SYS_BIND: case SYS_CONNECT: case SYS_LISTEN:
        case SYS_ACCEPT: case SYS_SENDTO: case SYS_RECVFROM: case SYS_SHUTDOWN:
        case SYS_SETSOCKOPT: case SYS_GETSOCKOPT: case SYS_GETSOCKNAME:
        case SYS_GETPEERNAME: case SYS_POLL: case SYS_NET_RESOLVE: case SYS_NET_INFO:
        case SYS_SOCKETPAIR: case SYS_SENDMSG: case SYS_RECVMSG:
            syscall_socket_call(regs, syscall_num, arg1, arg2, arg3);
            break;

        case SYS_IOCTL: {
            int fd = (int)arg1;
            unsigned int request = arg2;
            int r;
            int islot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            syscall_console_alias(&fd, &islot);
            if (islot >= 0 && g_fds[islot].pty) {
                unsigned int size = pty_ioctl_size(request);
                if (size && (!arg3 || !syscall_user_range_valid(regs, arg3, size))) r = -EFAULT;
                else r = pty_ioctl(g_fds[islot].pty - 1, g_fds[islot].pty_master, request, (void*)arg3,
                                   usercmd_current_pid());
            } else if (islot >= 0 || fd < 0 || fd > 2) {
                r = islot >= 0 ? -25 /* ENOTTY */ : -9; /* EBADF */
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

        case SYS_FLOCK:
            regs->eax = (unsigned int)syscall_flock(syscall_find_fd_slot(usercmd_current_pid(), (int)arg1), arg2);
            break;
        case SYS_FCNTL: {
            int fd = (int)arg1;
            int cmd = (int)arg2;
            int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (slot < 0 && (fd < 0 || fd > 2)) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if (cmd == 0) { /* F_DUPFD */
                int temp;
                slot = syscall_dup_source(usercmd_current_pid(), fd, &temp);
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
                if (dst < 0 || newfd < 0) {
                    syscall_dup_source_done(slot, temp);
                    regs->eax = (unsigned int)-1;
                    break;
                }
                syscall_fd_share(slot);
                g_fds[dst] = g_fds[slot];
                g_fds[dst].fd_num = newfd;
                g_fds[dst].cloexec = 0;
                syscall_fd_add_ref(dst);
                syscall_dup_source_done(slot, temp);
                regs->eax = (unsigned int)newfd;
            } else if (cmd == 1) { /* F_GETFD */
                regs->eax = slot >= 0 && g_fds[slot].cloexec ? 1u : 0u;
            } else if (cmd == 2) { /* F_SETFD: FD_CLOEXEC is the only flag */
                if (slot >= 0) g_fds[slot].cloexec = (arg3 & 1u) != 0;
                regs->eax = 0;
            } else if (cmd == 3) { /* F_GETFL */
                syscall_console_alias(&fd, &slot);
                regs->eax = (slot >= 0) ? g_fds[slot].flags
                                        : (OPEN_RDWR | g_stdio_status_flags[fd]);
            } else if (cmd == 1033 || cmd == 1034) { /* F_ADD_SEALS, F_GET_SEALS: memfd only */
                if (slot < 0 || !g_fds[slot].shm) {
                    regs->eax = (unsigned int)-EINVAL;
                } else if (cmd == 1034) {
                    regs->eax = (unsigned int)shm_get_seals(g_fds[slot].shm - 1);
                } else if ((g_fds[slot].flags & OPEN_ACCMODE) == OPEN_RDONLY) {
                    regs->eax = (unsigned int)-EPERM;
                } else {
                    regs->eax = (unsigned int)shm_add_seals(g_fds[slot].shm - 1, arg3);
                }
            } else if (cmd == 5 || cmd == 6 || cmd == 7) { /* F_GETLK, F_SETLK, F_SETLKW */
                regs->eax = (unsigned int)syscall_fcntl_lock(regs, slot, cmd, arg3);
            } else if (cmd == 4) { /* F_SETFL */
                /* Only status flags (O_APPEND, O_NONBLOCK) change; keep the access mode. */
                syscall_console_alias(&fd, &slot);
                if (slot >= 0) {
                    syscall_set_status_flags(slot, arg3);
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
            char absolute_path[VFS_PATH_MAX];
            sys_dirent_t* out = (sys_dirent_t*)arg2;
            unsigned int max_entries = arg3;
            if (!out || max_entries == 0 || max_entries > 256u ||
                !syscall_user_string_valid(regs, (const char*)arg1, SYSCALL_USER_PATH_MAX) ||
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
    char path[VFS_PATH_MAX], parent[VFS_PATH_MAX];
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
    if (number != SYS_DUP && number != SYS_DUP2) syscall_console_alias(&fd, &slot);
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
            if (g_fds[slot].pipe || g_fds[slot].sock || g_fds[slot].unix_sock || g_fds[slot].pty ||
                g_fds[slot].evfd || g_fds[slot].epoll) return ESPIPE;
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
        /* Page memory: with VFS_PATH_MAX-byte paths the table is too big
           for the kernel heap. It lives as long as the kernel. */
        g_fds = (fd_table_t*)paging_alloc_kernel_pages(
            (MAX_FDS * (unsigned int)sizeof(fd_table_t) + 4095u) / 4096u);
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

/* poll(2) readiness of standard input (the console or a CykShell pipeline). */
int syscall_stdin_poll(void) {
    if (g_pipe_active && pipe_has_input()) return NET_POLLIN;
    if (g_terminal && g_terminal->poll_in) return g_terminal->poll_in() ? NET_POLLIN : 0;
    return has_key() > 0 ? NET_POLLIN : 0; /* negative: no keyboard driver */
}
