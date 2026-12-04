#ifndef CYKOS_NET_INTERNAL_H
#define CYKOS_NET_INTERNAL_H

/* Shared between the IPv4 core (net.c) and the socket/TCP layer (netsock.c).
 * All addresses and ports passed between these functions are in host byte
 * order; conversion happens only when headers are read or written. */

#include "sched.h"
#include "random.h"

#define IP_PROTO_ICMP  1u
#define IP_PROTO_TCP   6u
#define IP_PROTO_UDP   17u

#define NET_IP_MAX     1500u   /* largest IPv4 datagram we send or accept */
#define NET_LOOPBACK   0x7F000001u

static inline unsigned short net_htons(unsigned short v) {
    return (unsigned short)((v << 8) | (v >> 8));
}
static inline unsigned int net_htonl(unsigned int v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}
#define net_ntohs net_htons
#define net_ntohl net_htonl

/* Big-endian field access that does not depend on packet alignment. */
static inline unsigned short net_get16(const unsigned char* p) {
    return (unsigned short)(((unsigned int)p[0] << 8) | p[1]);
}
static inline unsigned int net_get32(const unsigned char* p) {
    return ((unsigned int)p[0] << 24) | ((unsigned int)p[1] << 16) |
           ((unsigned int)p[2] << 8) | p[3];
}
static inline void net_put16(unsigned char* p, unsigned int v) {
    p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v;
}
static inline void net_put32(unsigned char* p, unsigned int v) {
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}

/* The stack is serialised by disabling interrupts (single CPU). Code that
 * waits must use net_wait_ms(), which lets timers and other tasks run. */
static inline unsigned int net_lock(void) {
    unsigned int flags;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
    return flags;
}
static inline void net_unlock(unsigned int flags) {
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}
static inline void net_wait_ms(unsigned int ms) {
    unsigned int flags;
    __asm__ volatile("pushf; pop %0; sti" : "=r"(flags) :: "memory");
    sched_sleep_ms(ms);
    if (!(flags & 0x200u)) __asm__ volatile("cli" ::: "memory");
}

/* Unpredictable values for TCP initial sequence numbers, ephemeral ports and
 * DNS/DHCP transaction IDs, so off-path hosts cannot guess them. */
static inline unsigned int net_random32(void) {
    unsigned int value;
    random_get_bytes(&value, sizeof(value));
    return value;
}

/* Internet checksum helpers. */
unsigned int net_csum_add(unsigned int sum, const void* data, unsigned int len);
unsigned short net_csum_fold(unsigned int sum);
unsigned int net_pseudo_sum(unsigned int src, unsigned int dst,
                            unsigned int proto, unsigned int len);

/* Routing and output. */
int net_is_local_addr(unsigned int ip);          /* 0.0.0.0, 127/8, our address */
unsigned int net_source_for(unsigned int dst);   /* source address for dst */
unsigned int net_normalize_dst(unsigned int dst);/* 0.0.0.0 -> 127.0.0.1 */
int net_prepare_route(unsigned int dst);         /* may wait for ARP; 0 or -errno */
int net_ip_output(unsigned int src, unsigned int dst, unsigned int proto,
                  const unsigned char* payload, unsigned int len); /* never waits */
int net_udp_output(unsigned int src, unsigned int dst, unsigned short sport,
                   unsigned short dport, const unsigned char* data, unsigned int len);

/* Upcalls into the socket layer (netsock.c). */
void netsock_init(void);
void tcp_input(unsigned int src, unsigned int dst, const unsigned char* seg, unsigned int len);
int  udp_socket_input(unsigned int src, unsigned int dst, unsigned short sport,
                      unsigned short dport, const unsigned char* data, unsigned int len);
void netsock_icmp_error(unsigned int proto, unsigned int inner_src, unsigned int inner_dst,
                        unsigned short sport, unsigned short dport, int err);
void netsock_timers(unsigned int now_ms);

#endif /* CYKOS_NET_INTERNAL_H */
