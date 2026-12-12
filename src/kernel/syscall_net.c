/* System calls on sockets (TCP/UDP in netsock.c, AF_UNIX in unixsock.c),
 * descriptor passing, and poll(2), split out of syscall.c. The descriptor
 * table and its helpers are shared through syscall_internal.h. */
#include "syscall.h"
#include "syscall_internal.h"
#include "cykastd.h"
#include "heap.h"
#include "usercmd.h"
#include "sched.h"
#include "net.h"
#include "terminal.h"
#include "input.h"
#include "unixsock.h"
#include "pty.h"
#include "../../libc/include/cykos/netinfo.h"
#include <stddef.h>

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
    syscall_fd_share(slot);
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
    char absolute[VFS_PATH_MAX];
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

int syscall_unix_unlink(const char* absolute_path) {
    unix_addr_t name;
    unsigned int length = strlen(absolute_path);
    if (!length || length >= UNIX_ADDR_MAX) return -ENOENT;
    name.len = length;
    memcpy(name.bytes, absolute_path, length);
    return unix_unlink_name(&name);
}

int syscall_unix_bound(const char* absolute_path) {
    unix_addr_t name;
    unsigned int length = strlen(absolute_path);
    if (!length || length >= UNIX_ADDR_MAX) return 0;
    name.len = length;
    memcpy(name.bytes, absolute_path, length);
    return unix_name_bound(&name);
}

/* unix_recv, giving received descriptors to the caller when `fds` has room
 * (count in *nfds) and closing the others. *ctrunc reports a loss. */
int syscall_unix_recv(int id, const unix_iov_t* iov, int iovcnt, int flags, int nonblock,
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

/* Whether an epoll set has an entry ready, without consuming edge-triggered
 * or one-shot state: what poll() reports for an epoll descriptor. Sets never
 * contain epoll descriptors (SYS_EPOLL_CTL refuses them), so this does not
 * recurse. */
static int syscall_epoll_pending(epoll_t* ep) {
    return epoll_peek(ep, syscall_fd_poll);
}

/* poll(2) readiness for any descriptor. */
int syscall_fd_poll(int fd) {
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    syscall_console_alias(&fd, &slot);
    if (slot >= 0) {
        fd_table_t* f = &g_fds[slot];
        if (f->sock) return sock_poll_events(f->sock - 1);
        if (f->unix_sock) return unix_poll(f->unix_sock - 1);
        if (f->pty) return pty_poll(f->pty - 1, f->pty_master);
        if (f->device == FD_DEVICE_INPUT) return input_poll(f->cursor);
        if (f->evfd) return eventfd_poll(f->evfd);
        if (f->epoll) return syscall_epoll_pending(f->epoll) ? NET_POLLIN : 0;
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
        return syscall_stdin_poll();
    }
    if (fd == FD_STDOUT || fd == FD_STDERR) return NET_POLLOUT;
    return NET_POLLNVAL;
}

void syscall_socket_call(registers_t* regs, unsigned int num,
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
        case SYS_NET_INFO: {
            if (!syscall_user_range_writable(regs, arg1, sizeof(cyk_net_info_t))) { r = -NET_EFAULT; break; }
            net_info_t info;
            if (net_get_info(&info) != 0) { r = -19; break; }   /* ENODEV: no network card */
            cyk_net_info_t* out = (cyk_net_info_t*)arg1;
            memset(out, 0, sizeof(*out));
            out->link_up = info.link_up ? 1u : 0u;
            memcpy(out->mac, info.mac, sizeof(out->mac));
            out->ip = info.ip;
            out->netmask = info.netmask;
            out->gateway = info.gateway;
            out->dns = info.dns;
            out->rx_packets = info.rx_packets;
            out->tx_packets = info.tx_packets;
            memcpy(out->hardware, info.hw_name, sizeof(out->hardware));
            out->hardware[sizeof(out->hardware) - 1] = 0;
            r = 0;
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

