/* CykOS socket layer: UDP sockets and a TCP implementation (RFC 793/1122
 * subset) behind a BSD-style API used by the syscall layer.
 *
 * TCP features: active and passive open, MSS option, sliding-window send with
 * go-back-N retransmission and exponential backoff, zero-window probing,
 * out-of-order reassembly (early segments wait in the receive ring and are
 * duplicate-acknowledged so the sender fast-retransmits the gap),
 * orderly close (FIN) in both directions, abortive close (RST) when unread
 * data is discarded, TIME_WAIT, and background completion of connections
 * whose descriptors were closed.
 *
 * All functions take the network lock; blocking calls wait with
 * net_wait_ms() and keep polling the NIC while they wait. */

#include "net.h"
#include "net_internal.h"
#include "heap.h"
#include "paging.h"
#include "cykastd.h"
#include "idt.h"

#define SOCKETS_FIRST   32  /* the socket table starts this big and doubles when full */
#define TCP_RX_BUF      (32u * 1024u)
#define TCP_TX_BUF      (16u * 1024u)
#define UDP_RX_BUF      (16u * 1024u)
_Static_assert(TCP_RX_BUF % 4096u == 0 && TCP_TX_BUF % 4096u == 0 && UDP_RX_BUF % 4096u == 0,
               "socket buffers are whole pages (sock_buf_alloc)");
#define TCP_MSS         1460u
#define TCP_DEFAULT_MSS 536u
#define TCP_RTO_INIT    1000u
#define TCP_RTO_MAX     30000u
#define TCP_SYN_RETRIES 6u
#define TCP_DATA_RETRIES 10u
#define TCP_TIME_WAIT_MS 2000u
#define TCP_ORPHAN_MS   30000u
#define TCP_BACKLOG_MAX 8
#define TCP_OOO_MAX     8   /* out-of-order ranges remembered per socket */

#define TCP_FIN 0x01u
#define TCP_SYN 0x02u
#define TCP_RST 0x04u
#define TCP_PSH 0x08u
#define TCP_ACK 0x10u

#define SEQ_LT(a, b)  ((int)((a) - (b)) < 0)
#define SEQ_LEQ(a, b) ((int)((a) - (b)) <= 0)
#define SEQ_GT(a, b)  ((int)((a) - (b)) > 0)
#define SEQ_GEQ(a, b) ((int)((a) - (b)) >= 0)

/* setsockopt levels/names (Linux values, matching the CykOS libc headers) */
#define SOL_SOCKET_    1
#define SO_REUSEADDR_  2
#define SO_TYPE_       3
#define SO_ERROR_      4
#define SO_ACCEPTCONN_ 30
#define SO_BROADCAST_  6
#define SO_SNDBUF_     7
#define SO_RCVBUF_     8
#define SO_KEEPALIVE_  9
#define SO_LINGER_     13
#define SO_RCVTIMEO_   20
#define SO_SNDTIMEO_   21
#define IPPROTO_TCP_   6
#define TCP_NODELAY_   1

enum {
    TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED,
    TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK,
    TCP_TIME_WAIT
};

typedef struct {
    int in_use;
    int refs;               /* descriptor references */
    int type;
    unsigned int lip, rip;
    unsigned short lport, rport;
    int bound;
    int connected;          /* UDP: default destination set */
    int error;              /* pending error (positive errno) */
    int shut_rd;
    int reuseaddr;
    unsigned int rcv_timeout, snd_timeout; /* ms, 0 = wait forever */

    unsigned char* rx;      /* TCP byte stream or UDP datagram records */
    unsigned int rx_cap, rx_head, rx_count;
    unsigned char* tx;      /* TCP: bytes from snd_una onwards */
    unsigned int tx_cap, tx_head, tx_count;
    unsigned int udp_queued;

    int state;
    unsigned int iss, irs, snd_una, snd_nxt, snd_wnd, rcv_nxt, mss;
    int fin_pending, fin_sent, peer_fin;
    unsigned int rto, rto_deadline, retries;
    unsigned int timewait_until, orphan_deadline;
    int orphaned;           /* no descriptor left; finish the close in background */

    /* Out-of-order data already stored in rx beyond rx_count: sequence
     * ranges [start, end), and a FIN that arrived ahead of missing data. */
    unsigned int ooo_start[TCP_OOO_MAX], ooo_end[TCP_OOO_MAX];
    int ooo_count;
    int ooo_fin;
    unsigned int ooo_fin_seq;

    int parent;             /* listener index for embryonic/queued children, else -1 */
    int backlog;
    int accept_q[TCP_BACKLOG_MAX];
    int aq_head, aq_count;
    int id;                 /* this socket's index in g_socks, kept for life */
} sock_t;

/* The sockets, g_sock_count of them. Each sock_t is allocated once and never
 * moves, because callers keep pointers to them across waits; only this
 * array of pointers grows (doubling, kernel heap) when every slot is in use. */
static sock_t** g_socks;
static int g_sock_count;
static unsigned short g_next_port;
static unsigned char* g_seg;       /* 60 + TCP_MSS bytes */

/* ======================================================================= */
/* Helpers                                                                  */
/* ======================================================================= */
static sock_t* sock_get(int id) {
    if (!g_socks || id < 0 || id >= g_sock_count || !g_socks[id]->in_use) return (sock_t*)0;
    return g_socks[id];
}

static int sock_index(const sock_t* s) { return s->id; }

/* Doubles the table (SOCKETS_FIRST slots the first time); 0 when out of
 * memory. The new sockets come in one block that is never freed. */
static int sock_grow(void) {
    int added = g_sock_count ? g_sock_count : SOCKETS_FIRST;
    sock_t** table = (sock_t**)kcalloc((size_t)(g_sock_count + added), sizeof(sock_t*));
    sock_t* block = (sock_t*)kcalloc((size_t)added, sizeof(sock_t));
    if (!table || !block) {
        if (table) free(table);
        if (block) free(block);
        return 0;
    }
    for (int i = 0; i < g_sock_count; i++) table[i] = g_socks[i];
    for (int i = 0; i < added; i++) {
        block[i].id = g_sock_count + i;
        block[i].parent = -1;
        table[g_sock_count + i] = &block[i];
    }
    if (g_socks) free(g_socks);
    g_socks = table;
    g_sock_count += added;
    return 1;
}

static void ring_write(unsigned char* buf, unsigned int cap, unsigned int head, unsigned int count,
                       const unsigned char* data, unsigned int len) {
    unsigned int pos = (head + count) % cap;
    unsigned int first = cap - pos < len ? cap - pos : len;
    memcpy(buf + pos, data, first);
    if (len > first) memcpy(buf, data + first, len - first);
}

static void ring_read(const unsigned char* buf, unsigned int cap, unsigned int head,
                      unsigned int offset, unsigned char* out, unsigned int len) {
    unsigned int pos = (head + offset) % cap;
    unsigned int first = cap - pos < len ? cap - pos : len;
    memcpy(out, buf + pos, first);
    if (len > first) memcpy(out + first, buf, len - first);
}

/* Socket buffers are whole pages from the page allocator, not the kernel
 * heap, which is small (heap.h) and would run out with a few dozen
 * connections. Capacities are multiples of the page size. */
static unsigned char* sock_buf_alloc(unsigned int cap) {
    return (unsigned char*)paging_alloc_kernel_pages(cap / 4096u);
}

static void sock_buf_free(unsigned char* buf, unsigned int cap) {
    if (buf) paging_free_kernel_pages(buf, cap / 4096u);
}

static void sock_free(sock_t* s) {
    sock_buf_free(s->rx, s->rx_cap);
    sock_buf_free(s->tx, s->tx_cap);
    int id = s->id;
    memset(s, 0, sizeof(*s));
    s->id = id;
}

static sock_t* sock_alloc(int type) {
    if (!g_socks) return (sock_t*)0;
    int i = 0;
    while (i < g_sock_count && g_socks[i]->in_use) i++;
    if (i == g_sock_count && !sock_grow()) return (sock_t*)0;
    {
        sock_t* s = g_socks[i];
        memset(s, 0, sizeof(*s));
        s->id = i;
        s->type = type;
        s->parent = -1;
        s->rto = TCP_RTO_INIT;
        s->mss = TCP_DEFAULT_MSS;
        s->rx_cap = type == NET_SOCK_STREAM ? TCP_RX_BUF : UDP_RX_BUF;
        s->rx = sock_buf_alloc(s->rx_cap);   /* shared by fork */
        if (type == NET_SOCK_STREAM) {
            s->tx_cap = TCP_TX_BUF;
            s->tx = sock_buf_alloc(s->tx_cap);
        }
        if (!s->rx || (type == NET_SOCK_STREAM && !s->tx)) {
            sock_free(s);
            return (sock_t*)0;
        }
        s->in_use = 1;
        return s;
    }
}

static int port_in_use(int type, unsigned short port, unsigned int ip, int ignore_timewait) {
    for (int i = 0; i < g_sock_count; i++) {
        sock_t* s = g_socks[i];
        if (!s->in_use || s->type != type || s->lport != port) continue;
        if (s->parent >= 0) continue;               /* children share the listener's port */
        if (ignore_timewait && s->state == TCP_TIME_WAIT) continue;
        if (s->lip == 0 || ip == 0 || s->lip == ip) return 1;
    }
    return 0;
}

static unsigned short ephemeral_port(int type) {
    if (g_next_port < 49152u) g_next_port = (unsigned short)(49152u + net_random32() % 16000u);
    for (unsigned int tries = 0; tries < 16384u; tries++) {
        unsigned short p = g_next_port++;
        if (g_next_port < 49152u) g_next_port = 49152u;
        if (!port_in_use(type, p, 0, 0)) return p;
    }
    return 0;
}

/* Releases a socket once nothing refers to it any more. */
static void sock_maybe_free(sock_t* s) {
    if (!s->in_use || s->refs > 0 || s->parent >= 0) return;
    if (s->type == NET_SOCK_STREAM && s->state != TCP_CLOSED && s->state != TCP_LISTEN) return;
    sock_free(s);
}

static void tcp_set_closed(sock_t* s, int err) {
    if (err && !s->error) s->error = err;
    s->state = TCP_CLOSED;
    s->rto_deadline = 0;
    if (s->parent >= 0 && s->refs == 0) {
        /* Embryonic or not-yet-accepted child: unlink from the listener. */
        sock_t* l = sock_get(s->parent);
        if (l) {
            for (int i = 0; i < l->aq_count; i++) {
                int idx = (l->aq_head + i) % TCP_BACKLOG_MAX;
                if (l->accept_q[idx] == sock_index(s)) {
                    for (int j = i; j + 1 < l->aq_count; j++) {
                        l->accept_q[(l->aq_head + j) % TCP_BACKLOG_MAX] =
                            l->accept_q[(l->aq_head + j + 1) % TCP_BACKLOG_MAX];
                    }
                    l->aq_count--;
                    break;
                }
            }
        }
        s->parent = -1;
    }
    sock_maybe_free(s);
}

/* ======================================================================= */
/* TCP output                                                               */
/* ======================================================================= */
static unsigned int tcp_rcv_window(const sock_t* s) {
    unsigned int w = s->rx_cap - s->rx_count;
    return w > 0xFFFFu ? 0xFFFFu : w;
}

/* Keeps an in-window segment that arrived ahead of rcv_nxt: its bytes go to
 * their final place in the receive ring (past the in-order data) and the
 * range is remembered until the gap before it is filled. */
static void tcp_store_ooo(sock_t* s, unsigned int seq, const unsigned char* data,
                          unsigned int len, int fin) {
    unsigned int off = seq - s->rcv_nxt;
    unsigned int space = s->rx_cap - s->rx_count;
    if (off >= space) return;
    if (len > space - off) { len = space - off; fin = 0; }
    unsigned int start = seq, end = seq + len;
    if (len) {
        /* Merge with overlapping or adjacent ranges. */
        for (int i = 0; i < s->ooo_count; i++) {
            if (SEQ_GT(start, s->ooo_end[i]) || SEQ_LT(end, s->ooo_start[i])) continue;
            if (SEQ_LT(s->ooo_start[i], start)) start = s->ooo_start[i];
            if (SEQ_GT(s->ooo_end[i], end)) end = s->ooo_end[i];
            s->ooo_start[i] = s->ooo_start[--s->ooo_count];
            s->ooo_end[i] = s->ooo_end[s->ooo_count];
            i = -1;   /* rescan: the grown range may now touch others */
        }
        if (s->ooo_count == TCP_OOO_MAX) return;   /* too fragmented: let it be resent */
        ring_write(s->rx, s->rx_cap, s->rx_head, s->rx_count + off, data, len);
        s->ooo_start[s->ooo_count] = start;
        s->ooo_end[s->ooo_count] = end;
        s->ooo_count++;
    }
    if (fin) {
        s->ooo_fin = 1;
        s->ooo_fin_seq = seq + len;
    }
}

/* After rcv_nxt advanced: absorb stored ranges that are now contiguous.
 * Returns 1 if a stored FIN became next in sequence. */
static int tcp_merge_ooo(sock_t* s) {
    for (int i = 0; i < s->ooo_count; i++) {
        if (SEQ_GT(s->ooo_start[i], s->rcv_nxt)) continue;
        if (SEQ_GT(s->ooo_end[i], s->rcv_nxt)) {
            unsigned int gained = s->ooo_end[i] - s->rcv_nxt;
            s->rx_count += gained;
            s->rcv_nxt = s->ooo_end[i];
        }
        s->ooo_start[i] = s->ooo_start[--s->ooo_count];
        s->ooo_end[i] = s->ooo_end[s->ooo_count];
        i = -1;
    }
    if (s->ooo_fin && s->rcv_nxt == s->ooo_fin_seq) {
        s->ooo_fin = 0;
        return 1;
    }
    return 0;
}

/* Sends one segment. Data, if any, comes from the transmit ring at offset
 * `data_off` from snd_una. */
static int tcp_xmit(sock_t* s, unsigned int seq, unsigned int flags,
                    unsigned int data_off, unsigned int len) {
    unsigned int hlen = (flags & TCP_SYN) ? 24u : 20u;
    unsigned char* h = g_seg;
    net_put16(h, s->lport);
    net_put16(h + 2, s->rport);
    net_put32(h + 4, seq);
    net_put32(h + 8, (flags & TCP_ACK) ? s->rcv_nxt : 0);
    h[12] = (unsigned char)((hlen / 4u) << 4);
    h[13] = (unsigned char)flags;
    net_put16(h + 14, tcp_rcv_window(s));
    net_put16(h + 16, 0);
    net_put16(h + 18, 0);
    if (flags & TCP_SYN) {
        h[20] = 2u; h[21] = 4u;
        net_put16(h + 22, TCP_MSS);
    }
    if (len) ring_read(s->tx, s->tx_cap, s->tx_head, data_off, h + hlen, len);
    unsigned int sum = net_pseudo_sum(s->lip, s->rip, IP_PROTO_TCP, hlen + len);
    net_put16(h + 16, net_csum_fold(net_csum_add(sum, h, hlen + len)));
    return net_ip_output(s->lip, s->rip, IP_PROTO_TCP, h, hlen + len);
}

static void tcp_send_ack(sock_t* s) {
    (void)tcp_xmit(s, s->snd_nxt, TCP_ACK, 0, 0);
}

static void tcp_send_rst_for(sock_t* s) {
    (void)tcp_xmit(s, s->snd_nxt, TCP_RST | TCP_ACK, 0, 0);
}

/* RST in reply to a segment that matches no connection. */
static void tcp_reset_unknown(unsigned int src, unsigned int dst, const unsigned char* seg,
                              unsigned int dlen) {
    unsigned int flags = seg[13];
    if (flags & TCP_RST) return;
    unsigned char h[20];
    memset(h, 0, sizeof(h));
    net_put16(h, net_get16(seg + 2));
    net_put16(h + 2, net_get16(seg));
    if (flags & TCP_ACK) {
        net_put32(h + 4, net_get32(seg + 8));
        h[13] = TCP_RST;
    } else {
        unsigned int ack = net_get32(seg + 4) + dlen + ((flags & TCP_SYN) ? 1u : 0u) +
                           ((flags & TCP_FIN) ? 1u : 0u);
        net_put32(h + 8, ack);
        h[13] = TCP_RST | TCP_ACK;
    }
    h[12] = 5u << 4;
    unsigned int sum = net_pseudo_sum(dst, src, IP_PROTO_TCP, 20u);
    net_put16(h + 16, net_csum_fold(net_csum_add(sum, h, 20u)));
    (void)net_ip_output(dst, src, IP_PROTO_TCP, h, 20u);
}

static void tcp_arm_timer(sock_t* s) {
    if (!s->rto_deadline) s->rto_deadline = idt_get_millis() + s->rto;
    if (!s->rto_deadline) s->rto_deadline = 1;
}

/* Sends whatever the window allows: new data, then a pending FIN. */
static void tcp_output(sock_t* s) {
    if (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT &&
        s->state != TCP_FIN_WAIT_1 && s->state != TCP_CLOSING && s->state != TCP_LAST_ACK) return;
    for (unsigned int guard = 0; guard < 64u; guard++) {
        unsigned int off = s->snd_nxt - s->snd_una;
        if (off < s->tx_count) {
            if (off >= s->snd_wnd) {
                if (s->snd_wnd == 0) tcp_arm_timer(s); /* persist: probe later */
                return;
            }
            unsigned int len = s->tx_count - off;
            if (len > s->mss) len = s->mss;
            if (len > s->snd_wnd - off) len = s->snd_wnd - off;
            if (tcp_xmit(s, s->snd_nxt, TCP_ACK | TCP_PSH, off, len) != 0) {
                tcp_arm_timer(s); /* e.g. ARP still pending: retry on timer */
                return;
            }
            s->snd_nxt += len;
            tcp_arm_timer(s);
            continue;
        }
        if (s->fin_pending && !s->fin_sent && off == s->tx_count) {
            if (tcp_xmit(s, s->snd_nxt, TCP_FIN | TCP_ACK, 0, 0) == 0) {
                s->snd_nxt++;
                s->fin_sent = 1;
            }
            tcp_arm_timer(s);
        }
        return;
    }
}

static void tcp_enter_time_wait(sock_t* s) {
    s->state = TCP_TIME_WAIT;
    s->rto_deadline = 0;
    s->timewait_until = idt_get_millis() + TCP_TIME_WAIT_MS;
}

/* ======================================================================= */
/* TCP input                                                                */
/* ======================================================================= */
static unsigned int tcp_parse_mss(const unsigned char* seg, unsigned int hlen) {
    unsigned int i = 20u;
    while (i < hlen) {
        unsigned int kind = seg[i];
        if (kind == 0u) break;
        if (kind == 1u) { i++; continue; }
        if (i + 1u >= hlen) break;
        unsigned int olen = seg[i + 1];
        if (olen < 2u || i + olen > hlen) break;
        if (kind == 2u && olen == 4u) {
            unsigned int mss = net_get16(seg + i + 2);
            if (mss < 64u) mss = 64u;
            return mss > TCP_MSS ? TCP_MSS : mss;
        }
        i += olen;
    }
    return TCP_DEFAULT_MSS;
}

static void tcp_listen_input(sock_t* l, unsigned int src, unsigned int dst,
                             const unsigned char* seg, unsigned int hlen, unsigned int dlen) {
    unsigned int flags = seg[13];
    if (flags & TCP_RST) return;
    if (flags & TCP_ACK) { tcp_reset_unknown(src, dst, seg, dlen); return; }
    if (!(flags & TCP_SYN)) return;

    int pending = 0;
    for (int i = 0; i < g_sock_count; i++) {
        if (g_socks[i]->in_use && g_socks[i]->parent == sock_index(l)) pending++;
    }
    if (pending >= l->backlog) return; /* drop; the peer retries */

    sock_t* c = sock_alloc(NET_SOCK_STREAM);
    if (!c) return;
    c->lip = dst;
    c->lport = l->lport;
    c->rip = src;
    c->rport = net_get16(seg);
    c->bound = 1;
    c->parent = sock_index(l);
    c->irs = net_get32(seg + 4);
    c->rcv_nxt = c->irs + 1u;
    c->iss = net_random32();
    c->snd_una = c->iss;
    c->snd_nxt = c->iss + 1u;
    c->snd_wnd = net_get16(seg + 14);
    c->mss = tcp_parse_mss(seg, hlen);
    c->state = TCP_SYN_RCVD;
    (void)tcp_xmit(c, c->iss, TCP_SYN | TCP_ACK, 0, 0);
    tcp_arm_timer(c);
}

static void tcp_syn_sent_input(sock_t* s, const unsigned char* seg, unsigned int hlen) {
    unsigned int flags = seg[13];
    unsigned int seq = net_get32(seg + 4);
    unsigned int ack = net_get32(seg + 8);
    if ((flags & TCP_ACK) && ack != s->iss + 1u) {
        if (!(flags & TCP_RST)) {
            unsigned int save_nxt = s->snd_nxt;
            s->snd_nxt = ack;
            (void)tcp_xmit(s, ack, TCP_RST, 0, 0);
            s->snd_nxt = save_nxt;
        }
        return;
    }
    if (flags & TCP_RST) {
        if (flags & TCP_ACK) tcp_set_closed(s, NET_ECONNREFUSED);
        return;
    }
    if (!(flags & TCP_SYN)) return;
    s->irs = seq;
    s->rcv_nxt = seq + 1u;
    s->mss = tcp_parse_mss(seg, hlen);
    if (flags & TCP_ACK) {
        s->snd_una = ack;
        s->snd_wnd = net_get16(seg + 14);
        s->state = TCP_ESTABLISHED;
        s->rto_deadline = 0;
        s->retries = 0;
        s->rto = TCP_RTO_INIT;
        tcp_send_ack(s);
        tcp_output(s);
    } else {
        s->state = TCP_SYN_RCVD; /* simultaneous open */
        (void)tcp_xmit(s, s->iss, TCP_SYN | TCP_ACK, 0, 0);
    }
}

void tcp_input(unsigned int src, unsigned int dst, const unsigned char* seg, unsigned int len) {
    if (!g_socks || len < 20u) return;
    unsigned int hlen = (unsigned int)(seg[12] >> 4) * 4u;
    if (hlen < 20u || hlen > len) return;
    unsigned int sum = net_pseudo_sum(src, dst, IP_PROTO_TCP, len);
    if (net_csum_fold(net_csum_add(sum, seg, len)) != 0) return;

    unsigned short sport = net_get16(seg);
    unsigned short dport = net_get16(seg + 2);
    unsigned int seq = net_get32(seg + 4);
    unsigned int ack = net_get32(seg + 8);
    unsigned int flags = seg[13];
    unsigned int wnd = net_get16(seg + 14);
    const unsigned char* data = seg + hlen;
    unsigned int dlen = len - hlen;

    sock_t* s = (sock_t*)0;
    sock_t* listener = (sock_t*)0;
    for (int i = 0; i < g_sock_count; i++) {
        sock_t* c = g_socks[i];
        if (!c->in_use || c->type != NET_SOCK_STREAM || c->lport != dport) continue;
        if (c->state == TCP_LISTEN) {
            if (c->lip == 0 || c->lip == dst) listener = c;
        } else if (c->state != TCP_CLOSED && c->rport == sport && c->rip == src && c->lip == dst) {
            s = c;
            break;
        }
    }
    if (!s) {
        if (listener) tcp_listen_input(listener, src, dst, seg, hlen, dlen);
        else tcp_reset_unknown(src, dst, seg, dlen);
        return;
    }

    if (s->state == TCP_SYN_SENT) {
        tcp_syn_sent_input(s, seg, hlen);
        return;
    }

    /* Synchronised states. */
    if (s->state == TCP_SYN_RCVD && (flags & TCP_SYN) && !(flags & TCP_ACK) && seq == s->irs) {
        (void)tcp_xmit(s, s->iss, TCP_SYN | TCP_ACK, 0, 0); /* our SYN|ACK was lost */
        return;
    }
    if (flags & TCP_RST) {
        unsigned int wnd_end = s->rcv_nxt + tcp_rcv_window(s) + 1u;
        if (SEQ_GEQ(seq, s->rcv_nxt) && SEQ_LT(seq, wnd_end)) {
            tcp_set_closed(s, s->state == TCP_SYN_RCVD ? NET_ECONNREFUSED : NET_ECONNRESET);
        }
        return;
    }
    if (flags & TCP_SYN) { tcp_send_ack(s); return; }
    if (!(flags & TCP_ACK)) return;

    /* Trim data we already have; keep segments that arrive ahead of a gap. */
    int fin = (flags & TCP_FIN) != 0;
    int need_ack = 0;
    if (SEQ_LT(seq, s->rcv_nxt)) {
        unsigned int skip = s->rcv_nxt - seq;
        if (skip > dlen) {
            if (dlen || fin) need_ack = 1;
            dlen = 0;
            fin = 0;
        } else {
            data += skip;
            dlen -= skip;
            seq = s->rcv_nxt;
            if (skip && !dlen && !fin) need_ack = 1;
        }
    }
    if (seq != s->rcv_nxt && (dlen || fin)) {
        if (SEQ_GT(seq, s->rcv_nxt) && !s->shut_rd &&
            (s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT_1 || s->state == TCP_FIN_WAIT_2))
            tcp_store_ooo(s, seq, data, dlen, fin);
        need_ack = 1;   /* duplicate ACK: the sender retransmits the gap */
        dlen = 0;
        fin = 0;
    }

    /* ACK processing */
    if (s->state == TCP_SYN_RCVD) {
        if (ack != s->iss + 1u) { tcp_reset_unknown(src, dst, seg, dlen); return; }
        s->snd_una = ack;
        s->snd_wnd = wnd;
        s->state = TCP_ESTABLISHED;
        s->rto_deadline = 0;
        s->retries = 0;
        sock_t* l = sock_get(s->parent);
        if (!l || l->state != TCP_LISTEN || l->aq_count >= TCP_BACKLOG_MAX) {
            tcp_send_rst_for(s);
            tcp_set_closed(s, NET_ECONNABORTED);
            return;
        }
        l->accept_q[(l->aq_head + l->aq_count) % TCP_BACKLOG_MAX] = sock_index(s);
        l->aq_count++;
    } else if (SEQ_GT(ack, s->snd_una) && SEQ_LEQ(ack, s->snd_nxt)) {
        unsigned int acked = ack - s->snd_una;
        int fin_acked = 0;
        if (acked > s->tx_count) {
            fin_acked = s->fin_sent;
            acked = s->tx_count;
        }
        s->tx_head = (s->tx_head + acked) % s->tx_cap;
        s->tx_count -= acked;
        s->snd_una = ack;
        s->retries = 0;
        s->rto = TCP_RTO_INIT;
        s->rto_deadline = 0;
        if (s->snd_una != s->snd_nxt) tcp_arm_timer(s);
        if (fin_acked) {
            if (s->state == TCP_FIN_WAIT_1) {
                s->state = TCP_FIN_WAIT_2;
            } else if (s->state == TCP_CLOSING) {
                tcp_enter_time_wait(s);
            } else if (s->state == TCP_LAST_ACK) {
                tcp_set_closed(s, 0);
                return;
            }
        }
    } else if (SEQ_GT(ack, s->snd_nxt)) {
        tcp_send_ack(s);
        return;
    }
    s->snd_wnd = wnd;

    /* Data */
    if (dlen) {
        if (s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT_1 || s->state == TCP_FIN_WAIT_2) {
            unsigned int space = s->rx_cap - s->rx_count;
            unsigned int take = dlen < space ? dlen : space;
            if (!s->shut_rd && take) {
                ring_write(s->rx, s->rx_cap, s->rx_head, s->rx_count, data, take);
                s->rx_count += take;
            } else if (s->shut_rd) {
                take = dlen; /* discard but acknowledge */
            }
            s->rcv_nxt += take;
            if (take < dlen) fin = 0; /* the FIN comes after data we could not take */
            if (!s->shut_rd && s->ooo_count + s->ooo_fin && tcp_merge_ooo(s)) fin = 1;
        }
        need_ack = 1;
    }

    /* FIN */
    if (fin) {
        s->rcv_nxt++;
        s->peer_fin = 1;
        need_ack = 1;
        switch (s->state) {
            case TCP_ESTABLISHED: s->state = TCP_CLOSE_WAIT; break;
            case TCP_FIN_WAIT_1:
                if (s->fin_sent && s->snd_una == s->snd_nxt) tcp_enter_time_wait(s);
                else s->state = TCP_CLOSING;
                break;
            case TCP_FIN_WAIT_2: tcp_enter_time_wait(s); break;
            case TCP_TIME_WAIT: s->timewait_until = idt_get_millis() + TCP_TIME_WAIT_MS; break;
            default: break;
        }
    }

    if (need_ack) tcp_send_ack(s);
    tcp_output(s);
}

/* ======================================================================= */
/* Timers                                                                   */
/* ======================================================================= */
static void tcp_timer(sock_t* s, unsigned int now) {
    if (s->state == TCP_TIME_WAIT) {
        if ((int)(now - s->timewait_until) >= 0) tcp_set_closed(s, 0);
        return;
    }
    if (s->orphaned && (int)(now - s->orphan_deadline) >= 0) {
        tcp_send_rst_for(s);
        tcp_set_closed(s, 0);
        return;
    }
    if (!s->rto_deadline || (int)(now - s->rto_deadline) < 0) return;

    int handshake = s->state == TCP_SYN_SENT || s->state == TCP_SYN_RCVD;
    int zero_window_probe = s->snd_una == s->snd_nxt && s->tx_count > 0 && s->snd_wnd == 0;
    if (!handshake && s->snd_una == s->snd_nxt && !zero_window_probe) {
        s->rto_deadline = 0;
        return;
    }
    s->retries++;
    if (s->retries > (handshake ? TCP_SYN_RETRIES : TCP_DATA_RETRIES)) {
        if (!handshake) tcp_send_rst_for(s);
        tcp_set_closed(s, NET_ETIMEDOUT);
        return;
    }
    s->rto = s->rto * 2u > TCP_RTO_MAX ? TCP_RTO_MAX : s->rto * 2u;
    s->rto_deadline = 0;

    if (s->state == TCP_SYN_SENT) {
        (void)tcp_xmit(s, s->iss, TCP_SYN, 0, 0);
    } else if (s->state == TCP_SYN_RCVD) {
        (void)tcp_xmit(s, s->iss, TCP_SYN | TCP_ACK, 0, 0);
    } else if (zero_window_probe) {
        if (tcp_xmit(s, s->snd_nxt, TCP_ACK, 0, 1u) == 0) s->snd_nxt++;
    } else {
        /* Go back to the oldest unacknowledged byte and resend. */
        s->snd_nxt = s->snd_una;
        s->fin_sent = 0;
        unsigned int wnd = s->snd_wnd;
        if (wnd == 0) s->snd_wnd = 1;
        tcp_output(s);
        s->snd_wnd = wnd;
    }
    tcp_arm_timer(s);
}

void netsock_timers(unsigned int now_ms) {
    if (!g_socks) return;
    static unsigned int last;
    if (now_ms == last) return;
    last = now_ms;
    for (int i = 0; i < g_sock_count; i++) {
        sock_t* s = g_socks[i];
        if (s->in_use && s->type == NET_SOCK_STREAM && s->state != TCP_CLOSED &&
            s->state != TCP_LISTEN) {
            tcp_timer(s, now_ms);
        }
    }
}

void netsock_icmp_error(unsigned int proto, unsigned int inner_src, unsigned int inner_dst,
                        unsigned short sport, unsigned short dport, int err) {
    if (!g_socks) return;
    for (int i = 0; i < g_sock_count; i++) {
        sock_t* s = g_socks[i];
        if (!s->in_use || s->lport != sport || s->rport != dport || s->rip != inner_dst) continue;
        if (s->lip != inner_src && s->lip != 0) continue;
        if (proto == IP_PROTO_TCP && s->type == NET_SOCK_STREAM && s->state == TCP_SYN_SENT) {
            tcp_set_closed(s, err);
        } else if (proto == IP_PROTO_UDP && s->type == NET_SOCK_DGRAM && s->connected) {
            s->error = err;
        }
        return;
    }
}

/* ======================================================================= */
/* UDP input                                                                */
/* ======================================================================= */
int udp_socket_input(unsigned int src, unsigned int dst, unsigned short sport,
                     unsigned short dport, const unsigned char* data, unsigned int len) {
    if (!g_socks) return -1;
    sock_t* match = (sock_t*)0;
    for (int i = 0; i < g_sock_count; i++) {
        sock_t* s = g_socks[i];
        if (!s->in_use || s->type != NET_SOCK_DGRAM || s->lport != dport) continue;
        if (s->lip != 0 && s->lip != dst && dst != 0xFFFFFFFFu) continue;
        if (s->connected && (s->rip != src || s->rport != sport)) continue;
        match = s;
        break;
    }
    if (!match) return -1;
    unsigned int need = 8u + len;
    if (match->rx_cap - match->rx_count < need) return 0; /* queue full: drop */
    unsigned char hdr[8];
    net_put32(hdr, src);
    net_put16(hdr + 4, sport);
    net_put16(hdr + 6, len);
    ring_write(match->rx, match->rx_cap, match->rx_head, match->rx_count, hdr, 8u);
    match->rx_count += 8u;
    ring_write(match->rx, match->rx_cap, match->rx_head, match->rx_count, data, len);
    match->rx_count += len;
    match->udp_queued++;
    return 0;
}

/* ======================================================================= */
/* Socket API                                                               */
/* ======================================================================= */
void netsock_init(void) {
    g_seg = (unsigned char*)malloc(60u + TCP_MSS);
    if (!g_seg || !sock_grow()) {
        g_socks = (sock_t**)0;
        g_sock_count = 0;
        return;
    }
}

/* Waits until `ready(s)` is true, the timeout passes or the socket fails. */
static int sock_wait(sock_t* s, int (*ready)(sock_t*), unsigned int timeout_ms) {
    unsigned int start = idt_get_millis();
    for (;;) {
        net_poll();
        if (!s->in_use) return -NET_EBADF;
        if (ready(s)) return 0;
        if (timeout_ms && idt_get_millis() - start >= timeout_ms) return -NET_EAGAIN;
        net_wait_ms(1u);
    }
}

int sock_create(int domain, int type, int protocol) {
    if (domain != 2) return -NET_EAFNOSUPPORT;
    if (type != NET_SOCK_STREAM && type != NET_SOCK_DGRAM) return -NET_EPROTOTYPE;
    if (protocol != 0 && !(type == NET_SOCK_STREAM && protocol == 6) &&
        !(type == NET_SOCK_DGRAM && protocol == 17)) return -NET_EPROTONOSUPPORT;
    unsigned int flags = net_lock();
    sock_t* s = sock_alloc(type);
    int id = s ? sock_index(s) : -NET_ENOBUFS;
    if (s) s->refs = 1;
    net_unlock(flags);
    return id;
}

void sock_ref(int id) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    if (s) s->refs++;
    net_unlock(flags);
}

void sock_release(int id) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    if (!s || --s->refs > 0) { net_unlock(flags); return; }

    if (s->type == NET_SOCK_DGRAM) {
        sock_free(s);
    } else if (s->state == TCP_LISTEN) {
        for (int i = 0; i < g_sock_count; i++) {
            sock_t* c = g_socks[i];
            if (c->in_use && c->parent == id) {
                tcp_send_rst_for(c);
                c->parent = -1;
                c->state = TCP_CLOSED;
                sock_free(c);
            }
        }
        sock_free(s);
    } else if (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) {
        if (s->rx_count > 0) {
            /* Unread data would be lost: abort like other systems do. */
            tcp_send_rst_for(s);
            tcp_set_closed(s, 0);
        } else {
            s->fin_pending = 1;
            s->state = s->state == TCP_ESTABLISHED ? TCP_FIN_WAIT_1 : TCP_LAST_ACK;
            s->orphaned = 1;
            s->orphan_deadline = idt_get_millis() + TCP_ORPHAN_MS;
            tcp_output(s);
        }
    } else if (s->state == TCP_FIN_WAIT_1 || s->state == TCP_FIN_WAIT_2 ||
               s->state == TCP_CLOSING || s->state == TCP_LAST_ACK || s->state == TCP_TIME_WAIT) {
        s->orphaned = 1;
        s->orphan_deadline = idt_get_millis() + TCP_ORPHAN_MS;
    } else {
        if (s->state == TCP_SYN_SENT || s->state == TCP_SYN_RCVD) tcp_send_rst_for(s);
        s->state = TCP_CLOSED;
        sock_free(s);
    }
    net_unlock(flags);
}

int sock_type(int id) {
    sock_t* s = sock_get(id);
    return s ? s->type : -NET_ENOTSOCK;
}

int sock_bind(int id, unsigned int ip, unsigned short port) {
    unsigned int flags = net_lock();
    int r = 0;
    sock_t* s = sock_get(id);
    if (!s) r = -NET_EBADF;
    else if (s->bound) r = -NET_EINVAL;
    else if (ip != 0 && ip != 0xFFFFFFFFu && !net_is_local_addr(ip)) r = -NET_EADDRNOTAVAIL;
    else {
        if (port == 0) port = ephemeral_port(s->type);
        else if (port_in_use(s->type, port, ip, s->reuseaddr)) r = -NET_EADDRINUSE;
        if (r == 0 && port == 0) r = -NET_EADDRINUSE;
        if (r == 0) {
            s->lip = ip == 0xFFFFFFFFu ? 0 : ip;
            s->lport = port;
            s->bound = 1;
        }
    }
    net_unlock(flags);
    return r;
}

static int ready_connected(sock_t* s) { return s->state != TCP_SYN_SENT; }

int sock_connect(int id, unsigned int ip, unsigned short port, int nonblock) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    if (!s) { net_unlock(flags); return -NET_EBADF; }
    ip = net_normalize_dst(ip);

    if (s->type == NET_SOCK_DGRAM) {
        if (!s->bound) {
            s->lport = ephemeral_port(NET_SOCK_DGRAM);
            s->bound = 1;
        }
        s->rip = ip;
        s->rport = port;
        s->connected = 1;
        s->error = 0;
        net_unlock(flags);
        return 0;
    }

    if (port == 0) r = -NET_ECONNREFUSED;
    else if (s->state == TCP_SYN_SENT) r = nonblock ? -NET_EALREADY : 0;
    else if (s->state == TCP_LISTEN) r = -NET_EINVAL;
    else if (s->state != TCP_CLOSED) r = -NET_EISCONN;
    else if (s->error) { r = -s->error; s->error = 0; }
    if (r != 0 || s->state == TCP_SYN_SENT) {
        if (r == 0) goto wait;
        net_unlock(flags);
        return r;
    }

    r = net_prepare_route(ip);
    if (r != 0) { net_unlock(flags); return r; }

    if (!s->bound) {
        s->lport = ephemeral_port(NET_SOCK_STREAM);
        s->bound = 1;
        if (!s->lport) { net_unlock(flags); return -NET_EADDRNOTAVAIL; }
    }
    s->lip = (s->lip && s->lip != 0xFFFFFFFFu) ? s->lip : net_source_for(ip);
    s->rip = ip;
    s->rport = port;
    s->iss = net_random32();
    s->snd_una = s->iss;
    s->snd_nxt = s->iss + 1u;
    s->snd_wnd = 0;
    s->tx_head = s->tx_count = 0;
    s->rx_head = s->rx_count = 0;
    s->fin_pending = s->fin_sent = s->peer_fin = 0;
    s->retries = 0;
    s->rto = TCP_RTO_INIT;
    s->rto_deadline = 0;
    s->state = TCP_SYN_SENT;
    (void)tcp_xmit(s, s->iss, TCP_SYN, 0, 0);
    tcp_arm_timer(s);
    if (nonblock) { net_unlock(flags); return -NET_EINPROGRESS; }

wait:
    (void)sock_wait(s, ready_connected, 0);
    if (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) r = 0;
    else { r = s->error ? -s->error : -NET_ECONNREFUSED; s->error = 0; }
    net_unlock(flags);
    return r;
}

int sock_listen(int id, int backlog) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    if (!s) r = -NET_EBADF;
    else if (s->type != NET_SOCK_STREAM) r = -NET_EOPNOTSUPP;
    else if (s->state != TCP_CLOSED && s->state != TCP_LISTEN) r = -NET_EINVAL;
    else {
        if (!s->bound) {
            s->lport = ephemeral_port(NET_SOCK_STREAM);
            s->bound = 1;
        }
        if (backlog < 1) backlog = 1;
        if (backlog > TCP_BACKLOG_MAX) backlog = TCP_BACKLOG_MAX;
        s->backlog = backlog;
        s->state = TCP_LISTEN;
    }
    net_unlock(flags);
    return r;
}

static int ready_accept(sock_t* s) { return s->aq_count > 0 || s->state != TCP_LISTEN; }

int sock_accept(int id, unsigned int* ip, unsigned short* port, int nonblock) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r;
    if (!s) r = -NET_EBADF;
    else if (s->type != NET_SOCK_STREAM || s->state != TCP_LISTEN) r = -NET_EINVAL;
    else {
        net_poll();
        if (s->aq_count == 0 && nonblock) r = -NET_EAGAIN;
        else {
            r = sock_wait(s, ready_accept, s->rcv_timeout);
            if (r == 0 && (s->state != TCP_LISTEN || s->aq_count == 0)) r = -NET_EINVAL;
            if (r == 0) {
                int child = s->accept_q[s->aq_head];
                s->aq_head = (s->aq_head + 1) % TCP_BACKLOG_MAX;
                s->aq_count--;
                sock_t* c = g_socks[child];
                c->parent = -1;
                c->refs = 1;
                if (ip) *ip = c->rip;
                if (port) *port = c->rport;
                r = child;
            }
        }
    }
    net_unlock(flags);
    return r;
}

static int ready_send(sock_t* s) {
    return s->tx_count < s->tx_cap || s->error ||
           (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT);
}

int sock_send(int id, const void* buf, unsigned int len, int nonblock,
              int has_dst, unsigned int dst_ip, unsigned short dst_port) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    if (!s) { net_unlock(flags); return -NET_EBADF; }

    if (s->type == NET_SOCK_DGRAM) {
        unsigned int ip = has_dst ? dst_ip : s->rip;
        unsigned short port = has_dst ? dst_port : s->rport;
        if (!has_dst && !s->connected) r = -NET_EDESTADDRREQ;
        else if (s->error) { r = -s->error; s->error = 0; }
        else if (len > NET_IP_MAX - 28u) r = -NET_EMSGSIZE;
        else if (ip == 0xFFFFFFFFu && !has_dst) r = -NET_EDESTADDRREQ;
        if (r == 0) {
            ip = net_normalize_dst(ip);
            r = net_prepare_route(ip);
        }
        if (r == 0) {
            if (!s->bound) {
                s->lport = ephemeral_port(NET_SOCK_DGRAM);
                s->bound = 1;
            }
            unsigned int src = s->lip ? s->lip : net_source_for(ip);
            r = net_udp_output(src, ip, s->lport, port, (const unsigned char*)buf, len);
            if (r == -NET_EAGAIN) r = -NET_EHOSTUNREACH;
            if (r == 0) r = (int)len;
        }
        net_unlock(flags);
        return r;
    }

    if (has_dst && s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT) {
        net_unlock(flags);
        return -NET_ENOTCONN;
    }
    const unsigned char* src = (const unsigned char*)buf;
    unsigned int sent = 0;
    unsigned int start = idt_get_millis();
    while (sent < len) {
        if (s->error) { r = -s->error; s->error = 0; break; }
        if (s->state == TCP_SYN_SENT && nonblock) { r = -NET_EAGAIN; break; }
        if (s->state != TCP_ESTABLISHED && s->state != TCP_CLOSE_WAIT &&
            s->state != TCP_SYN_SENT) {
            /* Never connected: ENOTCONN; connection gone or closing: EPIPE. */
            r = (s->state == TCP_CLOSED && s->rport == 0) || s->state == TCP_LISTEN
                ? -NET_ENOTCONN : -NET_EPIPE;
            break;
        }
        if (s->fin_pending) { r = -NET_EPIPE; break; }
        unsigned int space = s->tx_cap - s->tx_count;
        if (space && s->state != TCP_SYN_SENT) {
            unsigned int n = len - sent < space ? len - sent : space;
            ring_write(s->tx, s->tx_cap, s->tx_head, s->tx_count, src + sent, n);
            s->tx_count += n;
            sent += n;
            tcp_output(s);
            continue;
        }
        if (nonblock) { if (!sent) r = -NET_EAGAIN; break; }
        if (s->snd_timeout && idt_get_millis() - start >= s->snd_timeout) {
            if (!sent) r = -NET_EAGAIN;
            break;
        }
        net_poll();
        if (!ready_send(s) || s->state == TCP_SYN_SENT) net_wait_ms(1u);
    }
    net_unlock(flags);
    if (sent) return (int)sent;
    return r;
}

static int ready_recv(sock_t* s) {
    if (s->type == NET_SOCK_DGRAM) return s->udp_queued > 0 || s->error;
    return s->rx_count > 0 || s->peer_fin || s->error || s->shut_rd ||
           (s->state != TCP_ESTABLISHED && s->state != TCP_SYN_SENT &&
            s->state != TCP_FIN_WAIT_1 && s->state != TCP_FIN_WAIT_2);
}

int sock_recv(int id, void* buf, unsigned int len, int nonblock, int peek,
              unsigned int* src_ip, unsigned short* src_port) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r;
    if (!s) { net_unlock(flags); return -NET_EBADF; }

    net_poll();
    if (!ready_recv(s)) {
        if (nonblock) { net_unlock(flags); return -NET_EAGAIN; }
        r = sock_wait(s, ready_recv, s->rcv_timeout);
        if (r != 0) { net_unlock(flags); return r; }
    }

    if (s->type == NET_SOCK_DGRAM) {
        if (s->udp_queued == 0) {
            r = s->error ? -s->error : -NET_EAGAIN;
            s->error = 0;
            net_unlock(flags);
            return r;
        }
        unsigned char hdr[8];
        ring_read(s->rx, s->rx_cap, s->rx_head, 0, hdr, 8u);
        unsigned int dlen = net_get16(hdr + 6);
        unsigned int n = dlen < len ? dlen : len;
        ring_read(s->rx, s->rx_cap, s->rx_head, 8u, (unsigned char*)buf, n);
        if (src_ip) *src_ip = net_get32(hdr);
        if (src_port) *src_port = net_get16(hdr + 4);
        if (!peek) {
            s->rx_head = (s->rx_head + 8u + dlen) % s->rx_cap;
            s->rx_count -= 8u + dlen;
            s->udp_queued--;
        }
        net_unlock(flags);
        return (int)n;
    }

    if (s->rx_count > 0 && !s->shut_rd) {
        unsigned int n = s->rx_count < len ? s->rx_count : len;
        unsigned int old_window = tcp_rcv_window(s);
        ring_read(s->rx, s->rx_cap, s->rx_head, 0, (unsigned char*)buf, n);
        if (!peek) {
            s->rx_head = (s->rx_head + n) % s->rx_cap;
            s->rx_count -= n;
            /* Tell the peer when the window opens up again. */
            if (old_window < s->mss * 2u && tcp_rcv_window(s) >= s->mss * 2u &&
                (s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT_1 ||
                 s->state == TCP_FIN_WAIT_2)) {
                tcp_send_ack(s);
            }
        }
        if (src_ip) *src_ip = s->rip;
        if (src_port) *src_port = s->rport;
        net_unlock(flags);
        return (int)n;
    }
    if (s->error) {
        r = -s->error;
        s->error = 0;
    } else if (s->peer_fin || s->shut_rd) {
        r = 0;
    } else if (s->state == TCP_CLOSED || s->state == TCP_LISTEN) {
        r = -NET_ENOTCONN;
    } else {
        r = 0;
    }
    net_unlock(flags);
    return r;
}

int sock_shutdown(int id, int how) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    if (!s) r = -NET_EBADF;
    else if (how < 0 || how > 2) r = -NET_EINVAL;
    else if (s->type == NET_SOCK_STREAM && s->state != TCP_ESTABLISHED &&
             s->state != TCP_CLOSE_WAIT && s->state != TCP_FIN_WAIT_1 &&
             s->state != TCP_FIN_WAIT_2 && s->state != TCP_LAST_ACK &&
             s->state != TCP_CLOSING && s->state != TCP_TIME_WAIT) r = -NET_ENOTCONN;
    else {
        if (how == 0 || how == 2) s->shut_rd = 1;
        if ((how == 1 || how == 2) && s->type == NET_SOCK_STREAM && !s->fin_pending) {
            if (s->state == TCP_ESTABLISHED) s->state = TCP_FIN_WAIT_1;
            else if (s->state == TCP_CLOSE_WAIT) s->state = TCP_LAST_ACK;
            s->fin_pending = 1;
            tcp_output(s);
        }
    }
    net_unlock(flags);
    return r;
}

int sock_getname(int id, int peer, unsigned int* ip, unsigned short* port) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    if (!s) r = -NET_EBADF;
    else if (peer) {
        int connected = s->type == NET_SOCK_DGRAM ? s->connected :
            (s->state != TCP_CLOSED && s->state != TCP_LISTEN && s->state != TCP_SYN_SENT);
        if (!connected) r = -NET_ENOTCONN;
        else { *ip = s->rip; *port = s->rport; }
    } else {
        *ip = s->lip;
        *port = s->lport;
    }
    net_unlock(flags);
    return r;
}

int sock_setopt(int id, int level, int name, const void* val, unsigned int len) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    const int* iv = (const int*)val;
    if (!s) r = -NET_EBADF;
    else if (level == SOL_SOCKET_) {
        if (name == SO_REUSEADDR_) {
            if (len < sizeof(int)) r = -NET_EINVAL; else s->reuseaddr = *iv != 0;
        } else if (name == SO_RCVTIMEO_ || name == SO_SNDTIMEO_) {
            if (len < 8u) r = -NET_EINVAL;
            else {
                const long* tv = (const long*)val; /* struct timeval { long sec; long usec; } */
                unsigned int ms = (unsigned int)tv[0] * 1000u + (unsigned int)tv[1] / 1000u;
                if (ms == 0 && (tv[0] || tv[1])) ms = 1;
                if (name == SO_RCVTIMEO_) s->rcv_timeout = ms; else s->snd_timeout = ms;
            }
        } else if (name == SO_KEEPALIVE_ || name == SO_BROADCAST_ || name == SO_SNDBUF_ ||
                   name == SO_RCVBUF_ || name == SO_LINGER_) {
            r = 0; /* accepted; buffer sizes are fixed */
        } else {
            r = -NET_ENOPROTOOPT;
        }
    } else if (level == IPPROTO_TCP_ && name == TCP_NODELAY_) {
        r = 0; /* segments are always sent immediately */
    } else {
        r = -NET_ENOPROTOOPT;
    }
    net_unlock(flags);
    return r;
}

int sock_getopt(int id, int level, int name, void* val, unsigned int* len) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int r = 0;
    int v = 0;
    if (!s) r = -NET_EBADF;
    else if (*len < sizeof(int)) r = -NET_EINVAL;
    else if (level == SOL_SOCKET_) {
        switch (name) {
            case SO_ERROR_: v = s->error; s->error = 0; break;
            case SO_TYPE_: v = s->type; break;
            case SO_ACCEPTCONN_: v = s->state == TCP_LISTEN; break;
            case SO_REUSEADDR_: v = s->reuseaddr; break;
            case SO_RCVBUF_: v = (int)s->rx_cap; break;
            case SO_SNDBUF_: v = (int)(s->tx_cap ? s->tx_cap : NET_IP_MAX); break;
            case SO_KEEPALIVE_: case SO_BROADCAST_: v = 0; break;
            default: r = -NET_ENOPROTOOPT; break;
        }
    } else if (level == IPPROTO_TCP_ && name == TCP_NODELAY_) {
        v = 1;
    } else {
        r = -NET_ENOPROTOOPT;
    }
    if (r == 0) {
        *(int*)val = v;
        *len = sizeof(int);
    }
    net_unlock(flags);
    return r;
}

int sock_poll_events(int id) {
    unsigned int flags = net_lock();
    sock_t* s = sock_get(id);
    int ev = 0;
    if (!s) {
        ev = NET_POLLNVAL;
    } else if (s->type == NET_SOCK_DGRAM) {
        if (s->udp_queued) ev |= NET_POLLIN;
        if (s->error) ev |= NET_POLLERR;
        ev |= NET_POLLOUT;
    } else if (s->state == TCP_LISTEN) {
        if (s->aq_count) ev |= NET_POLLIN;
    } else {
        if (s->rx_count || s->peer_fin || s->shut_rd) ev |= NET_POLLIN;
        if ((s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT) &&
            !s->fin_pending && s->tx_count < s->tx_cap) ev |= NET_POLLOUT;
        if (s->error) ev |= NET_POLLERR | NET_POLLOUT;
        if (s->state == TCP_CLOSED && s->bound) ev |= NET_POLLHUP | NET_POLLIN;
        if (s->peer_fin && s->fin_pending) ev |= NET_POLLHUP;
    }
    net_unlock(flags);
    return ev;
}
