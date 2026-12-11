/* AF_UNIX sockets (see unixsock.h).
 *
 * Every socket has a receive queue: a 64 KiB ring of page frames holding the
 * bytes, and a list of segments describing them. A datagram or SEQPACKET
 * message is one segment; stream data is one segment per write that carries
 * descriptors, while plain stream writes merge into the last segment. A
 * segment also holds the in-flight descriptor handles sent with its bytes and,
 * for datagrams, the sender's name.
 *
 * A connection is two sockets pointing at each other. connect() makes the
 * server's end at once and queues it on the listener until accept() takes it.
 * Sockets refer to each other by index; destroying one clears every reference
 * to it. Blocking calls sleep in 1 ms steps and give up with -EINTR when the
 * caller is being stopped.
 *
 * All of this runs in system calls, which are not preempted, so there is no
 * locking; state is re-checked after every sleep. Memory is kernel-owned
 * (kcalloc, page frames): sockets outlive the process that made them. */
#include "unixsock.h"
#include "heap.h"
#include "cykastd.h"
#include "paging.h"
#include "sched.h"
#include "usercmd.h"
#include "permissions.h"
#include "syscall.h"
#include "../../libc/include/cykos/errno.h"

#define UNIX_MAX_SOCKETS 128
#define UNIX_MAX_SEGMENTS 512       /* per queue */
#define UNIX_BACKLOG_MAX 32
#define UNIX_PAGE 4096u
#define UNIX_FRAMES (UNIX_QUEUE_SIZE / UNIX_PAGE)

#define POLL_IN  0x01
#define POLL_OUT 0x04
#define POLL_HUP 0x10

enum { UNIX_UNCONNECTED, UNIX_LISTENING, UNIX_CONNECTED };

typedef struct unix_segment {
    struct unix_segment* next;
    unsigned int len;           /* bytes of this segment still queued */
    int nfds;
    int* fds;                   /* in-flight handles */
    unix_addr_t* from;          /* datagrams: the sender's name */
} unix_segment_t;

typedef struct {
    int in_use;
    int type;
    int state;
    unsigned int refs;          /* descriptors; 0 while waiting in a listener's queue */
    int peer;                   /* connected or default peer, -1 for none */
    int peer_closed;            /* the peer went away */
    int peer_shut_write;        /* the peer will send no more */
    int shut_read, shut_write;
    unix_addr_t name;
    int bound;                  /* `name` was bound here and can be found (not unlinked) */
    unix_cred_t cred;
    /* listening */
    int backlog;
    int pending[UNIX_BACKLOG_MAX];
    int pending_count;
    /* receive queue */
    unsigned int frames[UNIX_FRAMES];
    unsigned int head, count;
    unix_segment_t* first;
    unix_segment_t* last;
    unsigned int segments;
} unix_sock_t;

static unix_sock_t* g_unix;

static unix_sock_t* unix_get(int id) {
    if (!g_unix || id < 0 || id >= UNIX_MAX_SOCKETS || !g_unix[id].in_use) return (void*)0;
    return &g_unix[id];
}

static void unix_wait(void) {
    __asm__ volatile("sti" ::: "memory");
    sched_sleep_ms(1u);
    __asm__ volatile("cli" ::: "memory");
}

/* -EAGAIN or -EINTR when a blocking call cannot wait, else 0. */
static int unix_cannot_wait(int nonblock) {
    if (nonblock) return -EAGAIN;
    if (usercmd_wait_interrupted()) return -EINTR;
    return 0;
}

static int unix_new(int type) {
    if (type != UNIX_SOCK_STREAM && type != UNIX_SOCK_DGRAM && type != UNIX_SOCK_SEQPACKET)
        return -EPROTONOSUPPORT;
    if (!g_unix) {
        g_unix = (unix_sock_t*)kcalloc(UNIX_MAX_SOCKETS, sizeof(unix_sock_t));
        if (!g_unix) return -ENOMEM;
    }
    for (int i = 0; i < UNIX_MAX_SOCKETS; i++) {
        unix_sock_t* s = &g_unix[i];
        if (s->in_use) continue;
        memset(s, 0, sizeof(*s));
        s->in_use = 1;
        s->type = type;
        s->peer = -1;
        s->cred.pid = usercmd_current_pid();
        s->cred.uid = permissions_uid();
        s->cred.gid = permissions_gid();
        return i;
    }
    return -ENFILE;
}

static int unix_name_equal(const unix_addr_t* a, const unix_addr_t* b) {
    if (a->len != b->len || !a->len) return 0;
    for (unsigned int i = 0; i < a->len; i++) {
        unsigned char x = a->bytes[i], y = b->bytes[i];
        if (a->bytes[0]) {   /* paths are case-insensitive, like the filesystem */
            if (x >= 'a' && x <= 'z') x = (unsigned char)(x - 32);
            if (y >= 'a' && y <= 'z') y = (unsigned char)(y - 32);
        }
        if (x != y) return 0;
    }
    return 1;
}

static int unix_lookup(const unix_addr_t* addr) {
    for (int i = 0; g_unix && i < UNIX_MAX_SOCKETS; i++) {
        if (g_unix[i].in_use && g_unix[i].bound && unix_name_equal(&g_unix[i].name, addr)) return i;
    }
    return -1;
}

/* ---- the receive queue ---- */

/* Copies n bytes between the ring (starting `offset` bytes after its head)
 * and the iovec array (starting `skip` bytes into it). */
static void unix_ring_copy(unix_sock_t* s, unsigned int offset, const unix_iov_t* iov, int iovcnt,
                           unsigned int skip, unsigned int n, int to_ring) {
    int v = 0;
    while (v < iovcnt && skip >= iov[v].len) skip -= iov[v++].len;
    while (n && v < iovcnt) {
        unsigned int pos = (s->head + offset) % UNIX_QUEUE_SIZE;
        unsigned int chunk = UNIX_PAGE - pos % UNIX_PAGE;
        if (chunk > n) chunk = n;
        if (chunk > iov[v].len - skip) chunk = iov[v].len - skip;
        unsigned char* ring = (unsigned char*)paging_frame_pointer(s->frames[pos / UNIX_PAGE]) + pos % UNIX_PAGE;
        unsigned char* user = (unsigned char*)iov[v].base + skip;
        if (to_ring) memcpy(ring, user, chunk);
        else memcpy(user, ring, chunk);
        offset += chunk;
        skip += chunk;
        n -= chunk;
        if (skip == iov[v].len) {
            v++;
            skip = 0;
        }
    }
}

static int unix_has_room(const unix_sock_t* s, unsigned int bytes) {
    return s->segments < UNIX_MAX_SEGMENTS && UNIX_QUEUE_SIZE - s->count >= bytes;
}

/* Appends n bytes (from `skip` into iov) as a segment of `target`. The
 * caller checked the room. */
static int unix_enqueue(unix_sock_t* target, const unix_iov_t* iov, int iovcnt, unsigned int skip,
                        unsigned int n, const int* fds, int nfds, const unix_addr_t* from) {
    if (!target->frames[0]) {
        for (unsigned int i = 0; i < UNIX_FRAMES; i++) {
            target->frames[i] = paging_alloc_frame();
            if (!target->frames[i]) {
                while (i--) {
                    paging_free_frame(target->frames[i]);
                    target->frames[i] = 0;
                }
                return -ENOBUFS;
            }
        }
    }
    unix_segment_t* last = target->last;
    int merge = target->type == UNIX_SOCK_STREAM && !nfds && last && !last->nfds;
    if (!merge) {
        unsigned int size = sizeof(unix_segment_t) + (unsigned int)nfds * sizeof(int) +
                            (from ? sizeof(unix_addr_t) : 0u);
        unix_segment_t* seg = (unix_segment_t*)kmalloc(size);
        if (!seg) return -ENOBUFS;
        memset(seg, 0, sizeof(*seg));
        seg->nfds = nfds;
        seg->fds = (int*)(seg + 1);
        for (int i = 0; i < nfds; i++) seg->fds[i] = fds[i];
        if (from) {
            seg->from = (unix_addr_t*)(seg->fds + nfds);
            *seg->from = *from;
        }
        if (last) last->next = seg;
        else target->first = seg;
        target->last = seg;
        target->segments++;
    }
    unix_ring_copy(target, target->count, iov, iovcnt, skip, n, 1);
    target->count += n;
    target->last->len += n;
    return 0;
}

/* Drops the first segment's bytes and the segment. */
static void unix_pop(unix_sock_t* s) {
    unix_segment_t* seg = s->first;
    s->head = (s->head + seg->len) % UNIX_QUEUE_SIZE;
    s->count -= seg->len;
    s->first = seg->next;
    if (!s->first) s->last = (void*)0;
    s->segments--;
    free(seg);
}

/* ---- lifetime ---- */

static void unix_destroy(int id) {
    unix_sock_t* s = &g_unix[id];
    if (s->state == UNIX_LISTENING) {
        for (int i = 0; i < s->pending_count; i++) unix_destroy(s->pending[i]);
        s->pending_count = 0;
    }
    for (int i = 0; i < UNIX_MAX_SOCKETS; i++) {
        unix_sock_t* other = &g_unix[i];
        if (i == id || !other->in_use || other->peer != id) continue;
        other->peer = -1;
        other->peer_closed = 1;
    }
    unix_segment_t* queue = s->first;
    for (unsigned int i = 0; i < UNIX_FRAMES; i++) paging_free_frame(s->frames[i]);
    memset(s, 0, sizeof(*s));
    /* Descriptors that were never received are closed last: closing one may
     * destroy other sockets. */
    while (queue) {
        unix_segment_t* next = queue->next;
        for (int i = 0; i < queue->nfds; i++) syscall_release_inflight(queue->fds[i]);
        free(queue);
        queue = next;
    }
}

int unix_create(int type, int* id_out) {
    int id = unix_new(type);
    if (id < 0) return id;
    g_unix[id].refs = 1;
    *id_out = id;
    return 0;
}

int unix_pair(int type, int* a_out, int* b_out) {
    int a = unix_new(type);
    if (a < 0) return a;
    int b = unix_new(type);
    if (b < 0) {
        memset(&g_unix[a], 0, sizeof(g_unix[a]));
        return b;
    }
    g_unix[a].refs = g_unix[b].refs = 1;
    g_unix[a].peer = b;
    g_unix[b].peer = a;
    g_unix[a].state = g_unix[b].state = UNIX_CONNECTED;
    *a_out = a;
    *b_out = b;
    return 0;
}

void unix_ref(int id) {
    unix_sock_t* s = unix_get(id);
    if (s) s->refs++;
}

void unix_unref(int id) {
    unix_sock_t* s = unix_get(id);
    if (!s || !s->refs) return;
    if (--s->refs == 0) unix_destroy(id);
}

int unix_type(int id) {
    unix_sock_t* s = unix_get(id);
    return s ? s->type : -EBADF;
}

int unix_is_listening(int id) {
    unix_sock_t* s = unix_get(id);
    return s && s->state == UNIX_LISTENING;
}

/* ---- naming and connecting ---- */

int unix_bind(int id, const unix_addr_t* addr) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    if (s->name.len || s->state != UNIX_UNCONNECTED || !addr->len) return -EINVAL;
    if (unix_lookup(addr) >= 0) return -EADDRINUSE;
    s->name = *addr;
    s->bound = 1;
    return 0;
}

int unix_name_bound(const unix_addr_t* addr) { return unix_lookup(addr) >= 0; }

int unix_unlink_name(const unix_addr_t* addr) {
    int id = unix_lookup(addr);
    if (id < 0) return -ENOENT;
    g_unix[id].bound = 0;   /* the socket stays; it can no longer be found */
    return 0;
}

int unix_listen(int id, int backlog) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    if (s->type == UNIX_SOCK_DGRAM) return -EOPNOTSUPP;
    if (s->state == UNIX_CONNECTED || !s->name.len) return -EINVAL;
    if (backlog < 1) backlog = 1;
    if (backlog > UNIX_BACKLOG_MAX) backlog = UNIX_BACKLOG_MAX;
    s->state = UNIX_LISTENING;
    s->backlog = backlog;
    s->cred.pid = usercmd_current_pid();   /* the peer credentials clients see */
    s->cred.uid = permissions_uid();
    s->cred.gid = permissions_gid();
    return 0;
}

int unix_connect(int id, const unix_addr_t* addr, int nonblock) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    if (!addr->len) return -EINVAL;
    if (s->type == UNIX_SOCK_DGRAM) {
        int target = unix_lookup(addr);
        if (target < 0) return -ECONNREFUSED;
        if (g_unix[target].type != s->type) return -EPROTOTYPE;
        s->peer = target;
        s->peer_closed = 0;
        return 0;
    }
    if (s->state == UNIX_CONNECTED) return -EISCONN;
    if (s->state == UNIX_LISTENING) return -EINVAL;
    for (;;) {
        int l = unix_lookup(addr);
        if (l < 0 || g_unix[l].state != UNIX_LISTENING)
            return l >= 0 && g_unix[l].type != s->type ? -EPROTOTYPE : -ECONNREFUSED;
        unix_sock_t* listener = &g_unix[l];
        if (listener->type != s->type) return -EPROTOTYPE;
        if (listener->pending_count < listener->backlog) {
            int server = unix_new(s->type);
            if (server < 0) return server == -ENFILE ? -EAGAIN : server;
            unix_sock_t* end = &g_unix[server];
            s = &g_unix[id];
            listener = &g_unix[l];
            end->state = UNIX_CONNECTED;
            end->peer = id;
            end->name = listener->name;
            end->cred = listener->cred;
            s->state = UNIX_CONNECTED;
            s->peer = server;
            listener->pending[listener->pending_count++] = server;
            return 0;
        }
        int r = unix_cannot_wait(nonblock);
        if (r) return r;
        unix_wait();
    }
}

int unix_accept(int id, int nonblock, int* id_out) {
    for (;;) {
        unix_sock_t* s = unix_get(id);
        if (!s) return -EBADF;
        if (s->state != UNIX_LISTENING) return -EINVAL;
        if (s->pending_count) {
            int server = s->pending[0];
            s->pending_count--;
            for (int i = 0; i < s->pending_count; i++) s->pending[i] = s->pending[i + 1];
            g_unix[server].refs = 1;
            *id_out = server;
            return 0;
        }
        int r = unix_cannot_wait(nonblock);
        if (r) return r;
        unix_wait();
    }
}

int unix_shutdown(int id, int how) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    if (how < 0 || how > 2) return -EINVAL;
    if (s->type != UNIX_SOCK_DGRAM && s->state != UNIX_CONNECTED) return -ENOTCONN;
    if (how != 1) s->shut_read = 1;
    if (how != 0) {
        s->shut_write = 1;
        unix_sock_t* peer = unix_get(s->peer);
        if (peer && s->type != UNIX_SOCK_DGRAM) peer->peer_shut_write = 1;
    }
    return 0;
}

int unix_name(int id, int peer, unix_addr_t* out) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    if (!peer) {
        *out = s->name;
        return 0;
    }
    unix_sock_t* p = unix_get(s->peer);
    if (!p) return -ENOTCONN;
    *out = p->name;
    return 0;
}

int unix_peer_cred(int id, unix_cred_t* out) {
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    unix_sock_t* p = unix_get(s->peer);
    if (!p || s->type == UNIX_SOCK_DGRAM) return -ENOTCONN;
    *out = p->cred;
    return 0;
}

/* ---- data ---- */

int unix_send(int id, const unix_iov_t* iov, int iovcnt, const int* fds, int nfds,
              const unix_addr_t* dest, int nonblock) {
    unsigned int total = 0;
    for (int i = 0; i < iovcnt; i++) {
        if (iov[i].len > UNIX_QUEUE_SIZE * 64u - total) return -EMSGSIZE;
        total += iov[i].len;
    }
    if (nfds < 0 || nfds > UNIX_MAX_FDS) return -EINVAL;
    unix_sock_t* s = unix_get(id);
    if (!s) return -EBADF;
    int stream = s->type == UNIX_SOCK_STREAM;
    if (!stream && total > UNIX_QUEUE_SIZE) return -EMSGSIZE;
    if (stream && !total) return 0;   /* nothing to carry descriptors with */
    unix_addr_t from = s->name;
    unsigned int sent = 0;
    for (;;) {
        s = unix_get(id);
        if (!s) return -EBADF;
        if (s->shut_write) return sent ? (int)sent : -EPIPE;
        int target;
        if (s->type == UNIX_SOCK_DGRAM) {
            if (dest && dest->len) {
                target = unix_lookup(dest);
                if (target < 0) return -ECONNREFUSED;
            } else {
                target = s->peer;
                if (target < 0) return s->peer_closed ? -ECONNREFUSED : -EDESTADDRREQ;
            }
            if (g_unix[target].type != s->type) return -EPROTOTYPE;
        } else {
            if (s->state != UNIX_CONNECTED) return -ENOTCONN;
            target = s->peer;
            if (target < 0 || s->peer_closed) return sent ? (int)sent : -EPIPE;
            if (g_unix[target].shut_read) return sent ? (int)sent : -EPIPE;
        }
        unix_sock_t* t = &g_unix[target];
        unsigned int want = total - sent;
        unsigned int room = t->segments < UNIX_MAX_SEGMENTS ? UNIX_QUEUE_SIZE - t->count : 0u;
        if (stream && room) {
            unsigned int n = want < room ? want : room;
            int r = unix_enqueue(t, iov, iovcnt, sent, n, sent ? (const int*)0 : fds, sent ? 0 : nfds,
                                 (const unix_addr_t*)0);
            if (r) return sent ? (int)sent : r;
            sent += n;
            if (sent == total) return (int)total;
            continue;
        }
        if (!stream && unix_has_room(t, total)) {
            int r = unix_enqueue(t, iov, iovcnt, 0, total, fds, nfds,
                                 s->type == UNIX_SOCK_DGRAM ? &from : (const unix_addr_t*)0);
            return r ? r : (int)total;
        }
        int r = unix_cannot_wait(nonblock);
        if (r) return sent ? (int)sent : r;
        unix_wait();
    }
}

int unix_recv(int id, const unix_iov_t* iov, int iovcnt, int flags, int nonblock,
              int* fds_out, int* nfds_out, unix_addr_t* from, int* msg_flags_out) {
    unsigned int want = 0;
    for (int i = 0; i < iovcnt; i++) {
        if (iov[i].len > 0x7FFFFFFFu - want) return -EINVAL;
        want += iov[i].len;
    }
    int peek = (flags & UNIX_RECV_PEEK) != 0;
    *nfds_out = 0;
    *msg_flags_out = 0;
    if (from) from->len = 0;
    for (;;) {
        unix_sock_t* s = unix_get(id);
        if (!s) return -EBADF;
        if (s->state == UNIX_LISTENING) return -EINVAL;
        if (s->first && !s->shut_read) {
            if (s->type != UNIX_SOCK_STREAM) {
                unix_segment_t* seg = s->first;
                unsigned int n = seg->len < want ? seg->len : want;
                unix_ring_copy(s, 0, iov, iovcnt, 0, n, 0);
                if (n < seg->len) *msg_flags_out |= UNIX_MSG_TRUNC;
                if (from && seg->from) *from = *seg->from;
                int result = (flags & UNIX_RECV_TRUNC) ? (int)seg->len : (int)n;
                if (!peek) {
                    for (int i = 0; i < seg->nfds; i++) fds_out[i] = seg->fds[i];
                    *nfds_out = seg->nfds;
                    unix_pop(s);
                }
                return result;
            }
            /* A stream read stops at the descriptors of another write. */
            unsigned int copied = 0, offset = 0;
            for (unix_segment_t* seg = s->first; seg && copied < want; ) {
                if (copied && seg->nfds) break;
                unsigned int n = seg->len < want - copied ? seg->len : want - copied;
                unix_ring_copy(s, offset, iov, iovcnt, copied, n, 0);
                copied += n;
                int had_fds = seg->nfds != 0;
                if (peek) {
                    offset += n;
                    seg = seg->next;
                } else {
                    for (int i = 0; i < seg->nfds; i++) fds_out[i] = seg->fds[i];
                    *nfds_out = seg->nfds;
                    seg->nfds = 0;
                    if (n == seg->len) {
                        unix_pop(s);
                    } else {
                        s->head = (s->head + n) % UNIX_QUEUE_SIZE;
                        s->count -= n;
                        seg->len -= n;
                    }
                    seg = s->first;
                }
                if (had_fds) break;
            }
            return (int)copied;
        }
        if (s->shut_read) return 0;
        if (s->type != UNIX_SOCK_DGRAM) {
            if (s->peer_closed || s->peer_shut_write) return 0;
            if (s->state != UNIX_CONNECTED) return -ENOTCONN;
        }
        int r = unix_cannot_wait(nonblock);
        if (r) return r;
        unix_wait();
    }
}

int unix_poll(int id) {
    unix_sock_t* s = unix_get(id);
    if (!s) return 0;
    if (s->state == UNIX_LISTENING) return s->pending_count ? POLL_IN : 0;
    int ev = 0;
    if (s->first || s->shut_read) ev |= POLL_IN;
    if (s->type == UNIX_SOCK_DGRAM) {
        unix_sock_t* p = unix_get(s->peer);
        if (!p || unix_has_room(p, 1u)) ev |= POLL_OUT;
        return ev;
    }
    if (s->state != UNIX_CONNECTED) return ev;
    if (s->peer_closed) return ev | POLL_IN | POLL_HUP;
    if (s->peer_shut_write) ev |= POLL_IN;
    unix_sock_t* p = unix_get(s->peer);
    if (s->shut_write || (p && unix_has_room(p, 1u))) ev |= POLL_OUT;
    return ev;
}
