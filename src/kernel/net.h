#ifndef CYKOS_NET_H
#define CYKOS_NET_H

typedef struct {
    int available;
    int link_up;
    unsigned char mac[6];
    unsigned int ip;       /* Host byte order: e.g. 0x0A00020F = 10.0.2.15 */
    unsigned int netmask;
    unsigned int gateway;
    unsigned int dns;
    unsigned int rx_packets;
    unsigned int tx_packets;
    char hw_name[32];
} net_info_t;

/* Error numbers returned (negated) by the network API; Linux values, which
 * the CykOS libc uses as well. */
#define NET_EPERM          1
#define NET_ENOENT         2
#define NET_EINTR          4
#define NET_EBADF          9
#define NET_EAGAIN        11
#define NET_ENOMEM        12
#define NET_EFAULT        14
#define NET_EINVAL        22
#define NET_EMFILE        24
#define NET_EPIPE         32
#define NET_ENOTSOCK      88
#define NET_EDESTADDRREQ  89
#define NET_EMSGSIZE      90
#define NET_EPROTOTYPE    91
#define NET_ENOPROTOOPT   92
#define NET_EPROTONOSUPPORT 93
#define NET_EOPNOTSUPP    95
#define NET_EAFNOSUPPORT  97
#define NET_EADDRINUSE    98
#define NET_EADDRNOTAVAIL 99
#define NET_ENETDOWN     100
#define NET_ENETUNREACH  101
#define NET_ECONNABORTED 103
#define NET_ECONNRESET   104
#define NET_ENOBUFS      105
#define NET_EISCONN      106
#define NET_ENOTCONN     107
#define NET_ETIMEDOUT    110
#define NET_ECONNREFUSED 111
#define NET_EHOSTUNREACH 113
#define NET_EALREADY     114
#define NET_EINPROGRESS  115

/* poll(2) event bits */
#define NET_POLLIN   0x001
#define NET_POLLPRI  0x002
#define NET_POLLOUT  0x004
#define NET_POLLERR  0x008
#define NET_POLLHUP  0x010
#define NET_POLLNVAL 0x020

#define NET_SOCK_STREAM 1
#define NET_SOCK_DGRAM  2

void net_init(void);
void net_poll(void);
int net_is_available(void);
int net_get_info(net_info_t* out);
int net_set_config(unsigned int ip, unsigned int netmask, unsigned int gateway);
int net_set_dns(unsigned int dns);
int net_dhcp(void);

/* Result of one echo request. `status` is 0 for an echo reply, 1 when an
 * ICMP error (destination unreachable / time exceeded) came back instead. */
typedef struct {
    int status;
    unsigned int rtt_ms;
    unsigned int ttl;
    unsigned int from_ip;
    int icmp_type;
    int icmp_code;
} net_ping_result_t;

/* Returns 0 (see result->status) or -errno: -NET_ETIMEDOUT, -NET_EHOSTUNREACH,
 * -NET_ENETDOWN. 0.0.0.0 and 127.0.0.0/8 are answered by the loopback path. */
int net_ping_ex(unsigned int dst_ip, unsigned short seq, unsigned int timeout_ms,
                net_ping_result_t* result);
int net_ping(unsigned int dst_ip, unsigned short seq, unsigned int timeout_ms,
             unsigned int* rtt_ms_out);

/* Resolves a host name or dotted-quad string to an IPv4 address (host byte
 * order). Returns 0, -NET_ENOENT (no such host), -NET_ETIMEDOUT, -NET_EINVAL
 * or -NET_ENETDOWN. */
int net_resolve(const char* name, unsigned int* out_ip);

int net_udp_send(unsigned int dst_ip, unsigned short src_port, unsigned short dst_port,
                 const unsigned char* payload, unsigned int len);

/* Socket layer (netsock.c). Socket ids are small non-negative integers;
 * addresses and ports are in host byte order. Negative returns are -errno. */
int sock_create(int domain, int type, int protocol);
void sock_ref(int id);
void sock_release(int id);
int sock_type(int id);
int sock_bind(int id, unsigned int ip, unsigned short port);
int sock_connect(int id, unsigned int ip, unsigned short port, int nonblock);
int sock_listen(int id, int backlog);
int sock_accept(int id, unsigned int* ip, unsigned short* port, int nonblock);
int sock_send(int id, const void* buf, unsigned int len, int nonblock,
              int has_dst, unsigned int dst_ip, unsigned short dst_port);
int sock_recv(int id, void* buf, unsigned int len, int nonblock, int peek,
              unsigned int* src_ip, unsigned short* src_port);
int sock_shutdown(int id, int how);
int sock_getname(int id, int peer, unsigned int* ip, unsigned short* port);
int sock_setopt(int id, int level, int name, const void* val, unsigned int len);
int sock_getopt(int id, int level, int name, void* val, unsigned int* len);
int sock_poll_events(int id);

#endif /* CYKOS_NET_H */
