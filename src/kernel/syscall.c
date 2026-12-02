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
#include "net.h"
#include "terminal.h"
#include "rtc.h"
#include "random.h"

// Maximum open file descriptors
#define MAX_FDS 32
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
#define OPEN_TRUNC   0x0200
#define OPEN_APPEND  0x0400
#define OPEN_NONBLOCK 0x0800
#define OPEN_LARGEFILE 0x8000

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
} fd_table_t;

static fd_table_t* g_fds;
static const char* g_pipe_input;
static unsigned int g_pipe_input_len;
static unsigned int g_pipe_input_pos;
static char* g_pipe_output;
static unsigned int g_pipe_output_capacity;
static unsigned int g_pipe_output_len;
static int g_pipe_active;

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
    for (int fd = 3; fd < MAX_FDS + 3; fd++) {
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

static void syscall_listdir_cb(const char* name, unsigned int size, unsigned char is_dir) {
    (void)size;
    if (!g_listdir_out || g_listdir_cnt >= g_listdir_cap || !name) return;
    sys_dirent_t* ent = &g_listdir_out[g_listdir_cnt++];
    ent->d_ino = g_listdir_cnt;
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
    memset(&g_fds[slot], 0, sizeof(g_fds[slot]));
}

/* A descriptor copy (dup, fork) shares the pipe or socket of the original. */
static void syscall_fd_add_ref(int slot) {
    if (g_fds[slot].pipe) {
        if (g_fds[slot].pipe_write) g_fds[slot].pipe->writers++;
        else g_fds[slot].pipe->readers++;
    }
    if (g_fds[slot].sock) sock_ref(g_fds[slot].sock - 1);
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

void syscall_flush_deferred_console(void) {
    if (syscall_graphics_mode_active()) return;
    unsigned int length = g_deferred_console_length;
    g_deferred_console_length = 0;
    for (unsigned int i = 0; i < length; i++) {
        deferred_console_char_t* item = &g_deferred_console[i];
        syscall_console_write(&item->value, 1u, item->is_error);
    }
}

void syscall_close_process_fds(unsigned int owner) {
    if (owner == 0) return;
    for (int i = 0; i < MAX_FDS; i++) {
        if (g_fds[i].in_use && g_fds[i].owner == owner) {
            syscall_close_fd_slot(i);
        }
    }
}

static int syscall_absolute_path(const char* path, char output[128]) {
    if (!path || !path[0]) return -1;
    /* Bound the scan so a malformed path cannot run into unrelated memory. */
    unsigned int length = 0;
    while (length < 128 && path[length]) length++;
    if (length == 128) return -1;
    if (path[0] == '/' || path[0] == '\\') {
        if (length >= 128) return -1;
        memcpy(output, path, length + 1);
        return 0;
    }

    char cwd[128];
    int cwd_length = vfs_getcwd(cwd, sizeof(cwd));
    if (cwd_length < 0) return -1;
    unsigned int separator = cwd_length > 1 ? 1 : 0;
    if ((unsigned int)cwd_length + separator + length >= 128) return -1;
    memcpy(output, cwd, (unsigned int)cwd_length);
    unsigned int offset = (unsigned int)cwd_length;
    if (separator) output[offset++] = '/';
    memcpy(output + offset, path, length + 1);
    return 0;
}

static int syscall_user_range_valid(const registers_t* regs,
                                    unsigned int address,
                                    unsigned int length) {
    if ((regs->cs & 3u) == 0) return 1; /* Legacy kernel-mode callers. */
    return paging_user_range_valid(address, length);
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
            if (!syscall_user_string_valid(regs, (const char*)a1,
                    number == SYS_PRINT_STRING ? 4096u : 128u)) return 0;
            break;
        default:
            break;
    }

    switch (number) {
        case SYS_SOUND_STREAM_WRITE:
            return a2 <= 0x100000u && (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_TIME:
            return !a1 || syscall_user_range_valid(regs, a1, 4u);
        case SYS_MOUSE_POLL:
            return syscall_user_range_valid(regs, a1, sizeof(cyk_mouse_state_t));
        case SYS_GETTIMEOFDAY:
            return (!a1 || syscall_user_range_valid(regs, a1, 8u)) &&
                   (!a2 || syscall_user_range_valid(regs, a2, 8u));
        case SYS_CLOCK_GETTIME:
            return syscall_user_range_valid(regs, a2, 8u);
        case SYS_GETRANDOM:
            return a2 <= 0x10000u && (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_WAIT:
            return !a1 || syscall_user_range_valid(regs, a1, sizeof(int));
        case SYS_WAITPID:
            return !a2 || syscall_user_range_valid(regs, a2, sizeof(int));
        case SYS_PIPE:
            return syscall_user_range_valid(regs, a1, 2u * sizeof(int));
        case SYS_READ:
        case SYS_WRITE:
        case SYS_FAT_READ:
        case SYS_FAT_WRITE:
        case SYS_VFS_READ_FILE:
        case SYS_VFS_WRITE_FILE:
            return a3 <= SYS_FILE_IO_LIMIT &&
                   (!a3 || syscall_user_range_valid(regs, a2, a3));
        case SYS_CYK_GETCWD:
            return a2 <= 128u && (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_GETCWD:
            /* Linux getcwd callers may pass PATH_MAX-sized buffers even
               though CykOS paths are currently limited to 128 bytes. GCC's
               libiberty retries with larger buffers when this syscall
               rejects the initial request, so validate a bounded range
               rather than requiring the buffer to be exactly path-sized. */
            return a2 <= SYS_FILE_IO_LIMIT &&
                   (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_STAT:
        case SYS_FSTAT:
            return syscall_user_range_valid(regs, a2, 13u * sizeof(unsigned int));
        case SYS_SOUND_PLAY_SAMPLE:
            return a2 <= SYS_FILE_IO_LIMIT &&
                   (!a2 || syscall_user_range_valid(regs, a1, a2));
        case SYS_GFX_INFO:
            return syscall_user_range_valid(regs, a1, 32u);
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

void syscall_pipe_begin(const char* input, unsigned int input_len, char* output, unsigned int output_capacity) {
    g_pipe_input = input;
    g_pipe_input_len = input_len;
    g_pipe_input_pos = 0;
    g_pipe_output = output;
    g_pipe_output_capacity = output_capacity;
    g_pipe_output_len = 0;
    g_pipe_active = 1;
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
    return output_len;
}

unsigned int syscall_pipe_write(const char* data, unsigned int length) {
    if (!g_pipe_active || !g_pipe_output || !data) return 0;
    unsigned int available = g_pipe_output_capacity - g_pipe_output_len;
    unsigned int written = length < available ? length : available;
    memcpy(g_pipe_output + g_pipe_output_len, data, written);
    g_pipe_output_len += written;
    return written;
}

int syscall_pipe_read(char* data, unsigned int length) {
    if (!g_pipe_active || !g_pipe_input || !data) return -1;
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
    return g_pipe_active && g_pipe_output != 0;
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

/* poll(2) readiness for any descriptor. */
static int syscall_fd_poll(int fd) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot >= 0) {
        fd_table_t* f = &g_fds[slot];
        if (f->sock) return sock_poll_events(f->sock - 1);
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
        if (g_pipe_active && g_pipe_input) return NET_POLLIN;
        if (g_terminal && g_terminal->poll_in) return g_terminal->poll_in() ? NET_POLLIN : 0;
        return has_key() > 0 ? NET_POLLIN : 0; /* negative: no keyboard driver */
    }
    if (fd == FD_STDOUT || fd == FD_STDERR) return NET_POLLOUT;
    return NET_POLLNVAL;
}

static void syscall_socket_call(registers_t* regs, unsigned int num,
                                unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    int r = 0;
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

static void syscall_handler(registers_t* regs) {
    unsigned int syscall_num = regs->eax;
    unsigned int arg1 = regs->ebx;
    unsigned int arg2 = regs->ecx;
    unsigned int arg3 = regs->edx;
    unsigned int arg4 = regs->esi;
    (void)arg4;

    if (!syscall_validate_user_arguments(regs, syscall_num, arg1, arg2, arg3, arg4)) {
        regs->eax = (unsigned int)-1;
        return;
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
                volatile unsigned short* vga =
                    (volatile unsigned short*)VGA_ADDRESS;
                vga[row * VGA_WIDTH + col] = (unsigned short)arg2;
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
            if (sched_current_pid() > 1u) {
                unsigned int pid = sched_current_pid();
                syscall_close_process_fds(pid);
                paging_space_t* space = sched_get_current_vm_space();
                sched_set_current_vm_space((void*)0);
                paging_switch_address_space((void*)0);
                if (space) paging_destroy_address_space(space);
                sched_exit((int)arg1);
            }
            if (usercmd_is_running()) {
                usercmd_terminate((int)arg1);
            }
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
            usercmd_clone_task_context((unsigned int)child_pid, child_space);
            regs->eax = (unsigned int)child_pid;
            break;
        }

        case SYS_EXECVE: {
            if (usercmd_execve((const char*)arg1, (char* const*)arg2,
                               (char* const*)arg3, regs) != 0) {
                regs->eax = (unsigned int)-1;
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
            int res = sched_waitpid(usercmd_current_pid(), (int)arg1, status_out, (int)arg3);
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
            if (slot >= 0 && g_fds[slot].sock) {
                regs->eax = (unsigned int)sock_send(g_fds[slot].sock - 1, buf, (unsigned int)count,
                                                    (g_fds[slot].flags & OPEN_NONBLOCK) != 0, 0, 0, 0);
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
                            if (nonblock) break;        /* partial write */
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
                if (permissions_check(file->path, CYK_PERMISSION_WRITE) != 0) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                if (file->flags & OPEN_APPEND) file->cursor = file->entry.size;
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
                if (g_pipe_active && g_pipe_output) {
                    regs->eax = syscall_pipe_write(buf, (unsigned int)count);
                } else if (syscall_graphics_mode_active()) {
                    syscall_defer_console_write(buf, (unsigned int)count, 0);
                    regs->eax = (unsigned int)count;
                } else {
                    syscall_console_write(buf, (unsigned int)count, 0);
                    regs->eax = (unsigned int)count;
                }
            } else if (fd == FD_STDERR) {
                if (syscall_graphics_mode_active()) {
                    syscall_defer_console_write(buf, (unsigned int)count, 1);
                } else {
                    syscall_console_write(buf, (unsigned int)count, 1);
                }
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
                if (g_pipe_active && g_pipe_input) {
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
            unsigned int supported_flags = OPEN_ACCMODE | OPEN_CREAT | OPEN_EXCL |
                OPEN_TRUNC | OPEN_APPEND | OPEN_LARGEFILE;
            char absolute_path[128];
            if (!filename || (flags & OPEN_ACCMODE) == 3 || (flags & ~supported_flags) != 0 ||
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
            } else {
                regs->eax = (unsigned int)-1;
            }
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

            pipe_buf_t* p = (pipe_buf_t*)calloc(1u, sizeof(pipe_buf_t));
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
            syscall_fd_add_ref(dst);
            regs->eax = (unsigned int)newfd;
            break;
        }

        case SYS_DUP2: {
            int oldfd = (int)arg1;
            int newfd = (int)arg2;
            if (newfd < 0 || newfd >= MAX_FDS + 3) { regs->eax = (unsigned int)-1; break; }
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
            regs->eax = (unsigned int)syscall_try_key_event();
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
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0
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
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0
                ? vfs_rmdir(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CHDIR:
        case SYS_CYK_CHDIR: {
            // arg1 = path
            char absolute_path[128];
            int res = syscall_absolute_path((const char*)arg1, absolute_path) == 0 &&
                permissions_check(absolute_path, CYK_PERMISSION_EXEC) == 0
                ? vfs_chdir(absolute_path) : -1;
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_CYK_GETCWD: {
            // arg1 = buffer, arg2 = max_bytes
            int res = vfs_getcwd((char*)arg1, (unsigned int)arg2);
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_GETCWD: {
            int res = vfs_getcwd((char*)arg1, arg2);
            regs->eax = res < 0 ? (unsigned int)-1 : arg1;
            break;
        }

        case SYS_UNLINK: {
            char absolute_path[128];
            regs->eax = (unsigned int)(syscall_absolute_path((const char*)arg1, absolute_path) == 0
                ? vfs_delete_file(absolute_path) : -1);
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
            int fslot = syscall_find_fd_slot(usercmd_current_pid(), fd);
            if (fslot < 0) {
                if (fd >= 0 && fd <= 2) {
                    memset(statbuf, 0, 13 * sizeof(unsigned int));
                    statbuf[2] = 0020666; // S_IFCHR
                    regs->eax = 0;
                    break;
                }
                regs->eax = (unsigned int)-1;
                break;
            }
            if (g_fds[fslot].sock) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[2] = 0140777; // S_IFSOCK
                regs->eax = 0;
                break;
            }
            if (g_fds[fslot].pipe) {
                memset(statbuf, 0, 13 * sizeof(unsigned int));
                statbuf[2] = 0010600; // S_IFIFO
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
            statbuf[2] = mode;
            statbuf[3] = 1;
            statbuf[4] = uid;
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
            if (lslot < 0 || g_fds[lslot].pipe || g_fds[lslot].sock) {
                regs->eax = (unsigned int)-1;
                break;
            }
            if ((int)arg3 == 0) base = 0;
            else if ((int)arg3 == 1) base = g_fds[lslot].cursor;
            else if ((int)arg3 == 2) base = g_fds[lslot].entry.size;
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
                regs->eax = (unsigned int)dpy->set_mode((int)arg1);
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
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_GFX_INFO: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->get_info && arg1) {
                regs->eax = (unsigned int)dpy->get_info((cyk_display_info_t*)arg1);
                if ((regs->cs & 3u) != 0)
                    ((cyk_display_info_t*)arg1)->framebuffer = (unsigned char*)0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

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
            if (syscall_user_string_valid(regs, path, 128)) {
                regs->eax = usercmd_dlopen(path, (int)arg2);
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

        case SYS_MUNMAP: {
            regs->eax = (unsigned int)usercmd_munmap(arg1, arg2);
            break;
        }

        case SYS_SOCKET: case SYS_BIND: case SYS_CONNECT: case SYS_LISTEN:
        case SYS_ACCEPT: case SYS_SENDTO: case SYS_RECVFROM: case SYS_SHUTDOWN:
        case SYS_SETSOCKOPT: case SYS_GETSOCKOPT: case SYS_GETSOCKNAME:
        case SYS_GETPEERNAME: case SYS_POLL: case SYS_NET_RESOLVE:
            syscall_socket_call(regs, syscall_num, arg1, arg2, arg3);
            break;

        case SYS_IOCTL: {
            int fd = (int)arg1;
            unsigned int request = arg2;
            int r;
            if (syscall_find_fd_slot(usercmd_current_pid(), fd) >= 0 || fd < 0 || fd > 2) {
                r = syscall_find_fd_slot(usercmd_current_pid(), fd) >= 0 ? -25 /* ENOTTY */
                                                                          : -9; /* EBADF */
            } else if (!g_terminal || !g_terminal->ioctl ||
                       (g_pipe_active && ((fd == 0 && g_pipe_input) ||
                                          (fd == 1 && g_pipe_output)))) {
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
                for (int cand = min_fd; cand < MAX_FDS + 3; cand++) {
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
                syscall_fd_add_ref(dst);
                regs->eax = (unsigned int)newfd;
            } else if (cmd == 1 || cmd == 2) { /* F_GETFD / F_SETFD */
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

        case SYS_LISTDIR: {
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
    /* Ctrl+C may interrupt this syscall at CPL0. Apply the pending abort to
     * the intact ring-3 return frame after the syscall body has unwound. */
    usercmd_apply_pending_app_abort(regs);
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
