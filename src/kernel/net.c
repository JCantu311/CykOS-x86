/* CykOS IPv4 core: Ethernet/ARP, IPv4 with a loopback interface, ICMP echo,
 * UDP demultiplexing, DHCP and a DNS resolver. TCP and the socket API live in
 * netsock.c.
 *
 * Concurrency: the NIC is polled, never interrupt driven. Every entry point
 * takes the network lock (interrupts off). Code that has to wait calls
 * net_wait_ms(), which briefly enables interrupts. net_poll() never nests, so
 * packet handlers must not wait: they use net_ip_output(), which drops the
 * packet (after sending an ARP request) when the next hop is not resolved yet;
 * TCP retransmission and the callers' own retries recover from that. */

#include "net.h"
#include "net_internal.h"
#include "modload.h"
#include "module.h"
#include "cykastd.h"
#include "idt.h"
#include "sched.h"

#define ETH_TYPE_ARP   0x0806u
#define ETH_TYPE_IPV4  0x0800u
#define ETH_HDR_LEN    14u
#define NET_FRAME_MAX  1536u

#define ICMP_ECHO_REPLY     0u
#define ICMP_DEST_UNREACH   3u
#define ICMP_ECHO_REQUEST   8u
#define ICMP_TIME_EXCEEDED 11u

#define ARP_OP_REQUEST 1u
#define ARP_OP_REPLY   2u
#define ARP_CACHE_SIZE 32u
#define ARP_ENTRY_TTL_MS (10u * 60u * 1000u)

#define LOOPBACK_SLOTS 48u /* a full 32 KiB TCP window of 1460-byte segments */
#define DNS_CACHE_SIZE 16u
#define DNS_NAME_MAX   253u

typedef struct {
    unsigned int ip;
    unsigned char mac[6];
    unsigned char valid;
    unsigned int updated_ms;
} arp_entry_t;

typedef struct {
    unsigned short len;
    unsigned char data[NET_IP_MAX];
} loop_pkt_t;

typedef struct {
    char name[DNS_NAME_MAX + 1];
    unsigned int ip;
    unsigned int expires_ms;
    unsigned char valid;
} dns_entry_t;

static cyk_net_driver_t* g_drv;
static unsigned char g_mac[6];
static unsigned int g_ip;
static unsigned int g_netmask;
static unsigned int g_gateway;
static unsigned int g_dns;
static unsigned int g_rx_packets;
static unsigned int g_tx_packets;
static unsigned short g_ip_id = 1;
static int g_poll_depth;

static arp_entry_t g_arp_cache[ARP_CACHE_SIZE];

/* Packets addressed to ourselves are queued here and handled by net_poll()
 * so that delivery never recurses into the sender. */
static loop_pkt_t* g_loop;
static unsigned int g_loop_head;
static unsigned int g_loop_count;

/* Scratch buffers; safe because the stack is serialised and output never
 * waits or re-enters net_poll(). They live on the heap to keep the kernel's
 * BSS small (the UEFI kernel must end below 0x180000). */
static unsigned char* g_rx_frame;
static unsigned char* g_loop_rx;
static unsigned char* g_tx_ip;
static unsigned char* g_tx_frame;
static unsigned char* g_icmp_reply;
static unsigned char* g_udp_out;

/* Ping state (one request outstanding at a time). */
static volatile int g_ping_busy;
static volatile int g_ping_done;
static unsigned short g_ping_id;
static unsigned short g_ping_seq;
static unsigned int g_ping_dst;
static net_ping_result_t g_ping_result;

/* DHCP state */
static volatile int g_dhcp_state; /* 0 idle, 1 wait offer, 2 got offer, 3 wait ack, 4 got ack */
static unsigned int g_dhcp_xid = 0x43594B01u;
static unsigned int g_dhcp_offered_ip;
static unsigned int g_dhcp_server_ip;
static unsigned int g_dhcp_offered_mask;
static unsigned int g_dhcp_offered_gw;
static unsigned int g_dhcp_offered_dns;

/* DNS state */
static dns_entry_t* g_dns_cache;
static volatile int g_dns_busy;
static volatile int g_dns_state;  /* 0 idle, 1 waiting, 2 answer, 3 no such name, 4 failure */
static unsigned short g_dns_id;
static unsigned short g_dns_port;
static unsigned int g_dns_server;  /* server the outstanding query went to */
static unsigned int g_dns_answer;
static unsigned int g_dns_ttl;

/* ======================================================================= */
/* Checksums                                                                */
/* ======================================================================= */
unsigned int net_csum_add(unsigned int sum, const void* data, unsigned int len) {
    const unsigned char* p = (const unsigned char*)data;
    while (len > 1u) {
        sum += ((unsigned int)p[0] << 8) | p[1];
        p += 2;
        len -= 2u;
    }
    if (len) sum += (unsigned int)p[0] << 8;
    return sum;
}

unsigned short net_csum_fold(unsigned int sum) {
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (unsigned short)~sum;
}

unsigned int net_pseudo_sum(unsigned int src, unsigned int dst,
                            unsigned int proto, unsigned int len) {
    return (src >> 16) + (src & 0xFFFFu) + (dst >> 16) + (dst & 0xFFFFu) + proto + len;
}

/* Checksum over data, stored big-endian at `out`. */
static void net_store_csum(unsigned char* out, unsigned int sum) {
    net_put16(out, net_csum_fold(sum));
}

/* ======================================================================= */
/* Addressing                                                               */
/* ======================================================================= */
static int net_is_loopback(unsigned int ip) {
    return ip == 0 || (ip >> 24) == 127u;
}

int net_is_local_addr(unsigned int ip) {
    return net_is_loopback(ip) || (g_ip != 0 && ip == g_ip);
}

unsigned int net_normalize_dst(unsigned int dst) {
    return dst == 0 ? NET_LOOPBACK : dst;
}

unsigned int net_source_for(unsigned int dst) {
    if (net_is_loopback(dst)) return NET_LOOPBACK;
    return g_ip;
}

static int net_is_broadcast(unsigned int ip) {
    if (ip == 0xFFFFFFFFu) return 1;
    return g_netmask != 0 && g_netmask != 0xFFFFFFFFu &&
           (ip & ~g_netmask) == ~g_netmask && (ip & g_netmask) == (g_ip & g_netmask);
}

static unsigned int net_next_hop(unsigned int dst) {
    if (g_netmask != 0 && (dst & g_netmask) != (g_ip & g_netmask)) return g_gateway;
    return dst;
}

/* ======================================================================= */
/* Ethernet and ARP                                                         */
/* ======================================================================= */
static void arp_cache_update(unsigned int ip, const unsigned char mac[6]) {
    if (ip == 0) return;
    unsigned int now = idt_get_millis();
    int slot = -1;
    unsigned int oldest = 0;
    for (unsigned int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (g_arp_cache[i].valid && g_arp_cache[i].ip == ip) { slot = (int)i; break; }
    }
    if (slot < 0) {
        for (unsigned int i = 0; i < ARP_CACHE_SIZE; i++) {
            if (!g_arp_cache[i].valid) { slot = (int)i; break; }
            if (now - g_arp_cache[i].updated_ms >= now - g_arp_cache[oldest].updated_ms) oldest = i;
        }
        if (slot < 0) slot = (int)oldest;
    }
    g_arp_cache[slot].ip = ip;
    memcpy(g_arp_cache[slot].mac, mac, 6u);
    g_arp_cache[slot].valid = 1;
    g_arp_cache[slot].updated_ms = now;
}

static int arp_cache_lookup(unsigned int ip, unsigned char out_mac[6]) {
    unsigned int now = idt_get_millis();
    for (unsigned int i = 0; i < ARP_CACHE_SIZE; i++) {
        if (g_arp_cache[i].valid && g_arp_cache[i].ip == ip) {
            if (now - g_arp_cache[i].updated_ms > ARP_ENTRY_TTL_MS) {
                g_arp_cache[i].valid = 0;
                return -1;
            }
            memcpy(out_mac, g_arp_cache[i].mac, 6u);
            return 0;
        }
    }
    return -1;
}

static int net_send_frame(const unsigned char dst_mac[6], unsigned short ethertype,
                          const unsigned char* payload, unsigned int len) {
    if (!g_drv || !g_drv->send_frame) return -NET_ENETDOWN;
    if (ETH_HDR_LEN + len > NET_FRAME_MAX) return -NET_EMSGSIZE;
    memcpy(g_tx_frame, dst_mac, 6u);
    memcpy(g_tx_frame + 6, g_mac, 6u);
    net_put16(g_tx_frame + 12, ethertype);
    memcpy(g_tx_frame + ETH_HDR_LEN, payload, len);
    unsigned int total = ETH_HDR_LEN + len;
    if (total < 60u) {
        memset(g_tx_frame + total, 0, 60u - total);
        total = 60u;
    }
    if (g_drv->send_frame(g_tx_frame, total) != 0) return -NET_ENOBUFS;
    g_tx_packets++;
    return 0;
}

static void arp_send(unsigned int op, const unsigned char target_mac[6], unsigned int target_ip,
                     const unsigned char dst_mac[6]) {
    unsigned char arp[28];
    net_put16(arp, 1u);
    net_put16(arp + 2, ETH_TYPE_IPV4);
    arp[4] = 6u;
    arp[5] = 4u;
    net_put16(arp + 6, op);
    memcpy(arp + 8, g_mac, 6u);
    net_put32(arp + 14, g_ip);
    memcpy(arp + 18, target_mac, 6u);
    net_put32(arp + 24, target_ip);
    (void)net_send_frame(dst_mac, ETH_TYPE_ARP, arp, sizeof(arp));
}

static void arp_request(unsigned int target_ip) {
    static const unsigned char bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const unsigned char zero[6] = { 0, 0, 0, 0, 0, 0 };
    arp_send(ARP_OP_REQUEST, zero, target_ip, bcast);
}

static void net_handle_arp(const unsigned char* pkt, unsigned int len) {
    if (len < 28u) return;
    if (net_get16(pkt) != 1u || net_get16(pkt + 2) != ETH_TYPE_IPV4) return;
    if (pkt[4] != 6u || pkt[5] != 4u) return;
    unsigned int op = net_get16(pkt + 6);
    unsigned int spa = net_get32(pkt + 14);
    unsigned int tpa = net_get32(pkt + 24);
    arp_cache_update(spa, pkt + 8);
    if (op == ARP_OP_REQUEST && g_ip != 0 && tpa == g_ip) {
        arp_send(ARP_OP_REPLY, pkt + 8, spa, pkt + 8);
    }
}

/* Looks up the Ethernet address for dst without waiting. On a miss it sends
 * an ARP request and returns -NET_EAGAIN. */
static int net_lookup_mac(unsigned int dst, unsigned char out_mac[6]) {
    if (net_is_broadcast(dst)) {
        memset(out_mac, 0xFF, 6u);
        return 0;
    }
    unsigned int hop = net_next_hop(dst);
    if (hop == 0) return -NET_ENETUNREACH;
    if (arp_cache_lookup(hop, out_mac) == 0) return 0;
    arp_request(hop);
    return -NET_EAGAIN;
}

int net_prepare_route(unsigned int dst) {
    unsigned int flags = net_lock();
    int result;
    dst = net_normalize_dst(dst);
    if (net_is_local_addr(dst)) {
        result = 0;
    } else if (!g_drv) {
        result = -NET_ENETDOWN;
    } else if (g_ip == 0 && dst != 0xFFFFFFFFu) {
        result = -NET_ENETUNREACH;
    } else {
        unsigned char mac[6];
        result = net_lookup_mac(dst, mac);
        for (int attempt = 0; result == -NET_EAGAIN && attempt < 3; attempt++) {
            if (attempt > 0) arp_request(net_next_hop(dst));
            unsigned int start = idt_get_millis();
            while (idt_get_millis() - start < 500u) {
                net_poll();
                if (arp_cache_lookup(net_next_hop(dst), mac) == 0) { result = 0; break; }
                net_wait_ms(2u);
            }
        }
        if (result == -NET_EAGAIN) result = -NET_EHOSTUNREACH;
    }
    net_unlock(flags);
    return result;
}

/* ======================================================================= */
/* IPv4 output and loopback                                                 */
/* ======================================================================= */
static void loopback_enqueue(const unsigned char* pkt, unsigned int len) {
    if (g_loop_count >= LOOPBACK_SLOTS || len > NET_IP_MAX) return; /* drop */
    unsigned int slot = (g_loop_head + g_loop_count) % LOOPBACK_SLOTS;
    memcpy(g_loop[slot].data, pkt, len);
    g_loop[slot].len = (unsigned short)len;
    g_loop_count++;
}

int net_ip_output(unsigned int src, unsigned int dst, unsigned int proto,
                  const unsigned char* payload, unsigned int len) {
    if (!g_tx_ip) return -NET_ENOBUFS;
    if (len > NET_IP_MAX - 20u) return -NET_EMSGSIZE;
    dst = net_normalize_dst(dst);
    int local = net_is_local_addr(dst);
    unsigned char mac[6];
    if (!local) {
        if (!g_drv) return -NET_ENETDOWN;
        if (g_ip == 0 && dst != 0xFFFFFFFFu) return -NET_ENETUNREACH;
        int r = net_lookup_mac(dst, mac);
        if (r != 0) return r;
    }

    unsigned char* ip = g_tx_ip;
    ip[0] = 0x45u;
    ip[1] = 0;
    net_put16(ip + 2, 20u + len);
    net_put16(ip + 4, g_ip_id++);
    net_put16(ip + 6, 0x4000u); /* don't fragment */
    ip[8] = 64u;
    ip[9] = (unsigned char)proto;
    net_put16(ip + 10, 0);
    net_put32(ip + 12, src);
    net_put32(ip + 16, dst);
    net_store_csum(ip + 10, net_csum_add(0, ip, 20u));
    memcpy(ip + 20, payload, len);

    if (local) {
        loopback_enqueue(ip, 20u + len);
        return 0;
    }
    return net_send_frame(mac, ETH_TYPE_IPV4, ip, 20u + len);
}

int net_udp_output(unsigned int src, unsigned int dst, unsigned short sport,
                   unsigned short dport, const unsigned char* data, unsigned int len) {
    unsigned char* udp = g_udp_out;
    if (!udp) return -NET_ENOBUFS;
    if (len > NET_IP_MAX - 28u) return -NET_EMSGSIZE;
    dst = net_normalize_dst(dst);
    net_put16(udp, sport);
    net_put16(udp + 2, dport);
    net_put16(udp + 4, 8u + len);
    net_put16(udp + 6, 0);
    if (len) memcpy(udp + 8, data, len);
    unsigned int sum = net_pseudo_sum(src, dst, IP_PROTO_UDP, 8u + len);
    unsigned short csum = net_csum_fold(net_csum_add(sum, udp, 8u + len));
    net_put16(udp + 6, csum ? csum : 0xFFFFu);
    return net_ip_output(src, dst, IP_PROTO_UDP, udp, 8u + len);
}

static void icmp_send_error(unsigned int type, unsigned int code,
                            const unsigned char* orig_ip, unsigned int orig_len) {
    unsigned char msg[8 + 28];
    unsigned int ihl = (unsigned int)(orig_ip[0] & 0x0Fu) * 4u;
    unsigned int copy = ihl + 8u;
    if (copy > orig_len) copy = orig_len;
    if (copy > 28u) copy = 28u;
    memset(msg, 0, 8u);
    msg[0] = (unsigned char)type;
    msg[1] = (unsigned char)code;
    memcpy(msg + 8, orig_ip, copy);
    net_store_csum(msg + 2, net_csum_add(0, msg, 8u + copy));
    unsigned int to = net_get32(orig_ip + 12);
    (void)net_ip_output(net_source_for(to), to, IP_PROTO_ICMP, msg, 8u + copy);
}

/* ======================================================================= */
/* ICMP                                                                     */
/* ======================================================================= */
static int icmp_error_to_errno(unsigned int type, unsigned int code) {
    if (type == ICMP_DEST_UNREACH) {
        if (code == 3u) return NET_ECONNREFUSED;    /* port unreachable */
        if (code == 0u || code == 6u) return NET_ENETUNREACH;
        return NET_EHOSTUNREACH;
    }
    return NET_EHOSTUNREACH;
}

static void net_handle_icmp(unsigned int src, unsigned int dst, unsigned int ttl,
                            const unsigned char* pkt, unsigned int len) {
    if (len < 8u || net_csum_fold(net_csum_add(0, pkt, len)) != 0) return;
    unsigned int type = pkt[0];

    if (type == ICMP_ECHO_REQUEST) {
        /* Never answer broadcast pings (smurf amplification). */
        if (len > NET_IP_MAX - 20u || net_is_broadcast(dst)) return;
        unsigned char* reply = g_icmp_reply;
        memcpy(reply, pkt, len);
        reply[0] = ICMP_ECHO_REPLY;
        reply[1] = 0;
        net_put16(reply + 2, 0);
        net_store_csum(reply + 2, net_csum_add(0, reply, len));
        (void)net_ip_output(dst, src, IP_PROTO_ICMP, reply, len);
        return;
    }

    if (type == ICMP_ECHO_REPLY) {
        if (!g_ping_done && net_get16(pkt + 4) == g_ping_id && net_get16(pkt + 6) == g_ping_seq &&
            (src == g_ping_dst || net_is_local_addr(g_ping_dst))) {
            g_ping_result.status = 0;
            g_ping_result.ttl = ttl;
            g_ping_result.from_ip = src;
            g_ping_done = 1;
        }
        return;
    }

    if ((type == ICMP_DEST_UNREACH || type == ICMP_TIME_EXCEEDED) && len >= 8u + 20u + 8u) {
        const unsigned char* inner = pkt + 8;
        unsigned int ihl = (unsigned int)(inner[0] & 0x0Fu) * 4u;
        if (ihl < 20u || 8u + ihl + 8u > len) return;
        unsigned int proto = inner[9];
        unsigned int inner_src = net_get32(inner + 12);
        unsigned int inner_dst = net_get32(inner + 16);
        const unsigned char* l4 = inner + ihl;
        if (proto == IP_PROTO_ICMP) {
            if (!g_ping_done && l4[0] == ICMP_ECHO_REQUEST &&
                net_get16(l4 + 4) == g_ping_id && net_get16(l4 + 6) == g_ping_seq) {
                g_ping_result.status = 1;
                g_ping_result.from_ip = src;
                g_ping_result.icmp_type = (int)type;
                g_ping_result.icmp_code = pkt[1];
                g_ping_result.ttl = ttl;
                g_ping_done = 1;
            }
        } else if ((proto == IP_PROTO_TCP || proto == IP_PROTO_UDP) && type == ICMP_DEST_UNREACH) {
            netsock_icmp_error(proto, inner_src, inner_dst, net_get16(l4), net_get16(l4 + 2),
                               icmp_error_to_errno(type, pkt[1]));
        }
    }
}

/* ======================================================================= */
/* DHCP                                                                     */
/* ======================================================================= */
static void net_handle_dhcp_packet(const unsigned char* p, unsigned int len) {
    if (len < 240u) return;
    if (p[0] != 2u) return; /* BOOTREPLY */
    if (net_get32(p + 4) != g_dhcp_xid) return;
    if (net_get32(p + 236) != 0x63825363u) return;

    unsigned int msg_type = 0, mask = 0, gw = 0, dns = 0, srv = 0;
    unsigned int i = 240u;
    while (i < len) {
        unsigned int opt = p[i++];
        if (opt == 0u) continue;
        if (opt == 255u || i >= len) break;
        unsigned int olen = p[i++];
        if (i + olen > len) break;
        if (opt == 53u && olen >= 1u) msg_type = p[i];
        else if (opt == 1u && olen >= 4u) mask = net_get32(p + i);
        else if (opt == 3u && olen >= 4u) gw = net_get32(p + i);
        else if (opt == 6u && olen >= 4u) dns = net_get32(p + i);
        else if (opt == 54u && olen >= 4u) srv = net_get32(p + i);
        i += olen;
    }

    unsigned int yiaddr = net_get32(p + 16);
    if (msg_type == 2u && g_dhcp_state == 1) { /* DHCPOFFER */
        g_dhcp_offered_ip = yiaddr;
        g_dhcp_server_ip = srv ? srv : net_get32(p + 20);
        g_dhcp_offered_mask = mask ? mask : 0xFFFFFF00u;
        g_dhcp_offered_gw = gw;
        g_dhcp_offered_dns = dns;
        g_dhcp_state = 2;
    } else if (msg_type == 5u && g_dhcp_state == 3) { /* DHCPACK */
        g_dhcp_offered_ip = yiaddr;
        if (mask) g_dhcp_offered_mask = mask;
        if (gw) g_dhcp_offered_gw = gw;
        if (dns) g_dhcp_offered_dns = dns;
        g_dhcp_state = 4;
    } else if (msg_type == 6u && g_dhcp_state == 3) { /* DHCPNAK */
        g_dhcp_state = 0;
    }
}

static int net_send_dhcp_msg(unsigned int msg_type, unsigned int req_ip, unsigned int srv_ip) {
    unsigned char* p = (unsigned char*)calloc(1u, 300u);
    if (!p) return -NET_ENOMEM;
    p[0] = 1u; /* BOOTREQUEST */
    p[1] = 1u;
    p[2] = 6u;
    net_put32(p + 4, g_dhcp_xid);
    net_put16(p + 10, 0x8000u); /* broadcast reply */
    memcpy(p + 28, g_mac, 6u);
    net_put32(p + 236, 0x63825363u);

    unsigned int i = 240u;
    p[i++] = 53u; p[i++] = 1u; p[i++] = (unsigned char)msg_type;
    if (msg_type == 3u && req_ip != 0) {
        p[i++] = 50u; p[i++] = 4u; net_put32(p + i, req_ip); i += 4u;
        if (srv_ip != 0) { p[i++] = 54u; p[i++] = 4u; net_put32(p + i, srv_ip); i += 4u; }
    }
    p[i++] = 55u; p[i++] = 3u; p[i++] = 1u; p[i++] = 3u; p[i++] = 6u;
    p[i++] = 255u;

    /* DHCP runs before we own an address: source 0.0.0.0, broadcast. */
    int res = net_udp_output(0, 0xFFFFFFFFu, 68u, 67u, p, i);
    free(p);
    return res;
}

static int net_dhcp_wait(int want_state) {
    unsigned int start = idt_get_millis();
    while (idt_get_millis() - start < 3000u) {
        net_poll();
        if (g_dhcp_state == want_state) return 0;
        if (g_dhcp_state == 0) return -1;
        net_wait_ms(5u);
    }
    return -1;
}

int net_dhcp(void) {
    if (!g_drv) return -1;
    unsigned int flags = net_lock();
    int result = -1;
    unsigned int saved_ip = g_ip;

    for (int attempt = 0; attempt < 2 && result != 0; attempt++) {
        g_dhcp_xid = g_dhcp_xid * 1103515245u + 12345u + net_random32();
        g_dhcp_offered_ip = g_dhcp_server_ip = 0;
        g_dhcp_offered_mask = g_dhcp_offered_gw = g_dhcp_offered_dns = 0;
        g_ip = 0;
        g_dhcp_state = 1;
        if (net_send_dhcp_msg(1u, 0, 0) != 0 || net_dhcp_wait(2) != 0 || g_dhcp_offered_ip == 0) {
            continue;
        }
        g_dhcp_state = 3;
        if (net_send_dhcp_msg(3u, g_dhcp_offered_ip, g_dhcp_server_ip) != 0 || net_dhcp_wait(4) != 0) {
            continue;
        }
        g_ip = g_dhcp_offered_ip;
        g_netmask = g_dhcp_offered_mask ? g_dhcp_offered_mask : 0xFFFFFF00u;
        g_gateway = g_dhcp_offered_gw;
        if (g_dhcp_offered_dns) g_dns = g_dhcp_offered_dns;
        result = 0;
    }
    if (result != 0) g_ip = saved_ip;
    g_dhcp_state = 0;
    net_unlock(flags);
    return result;
}

/* ======================================================================= */
/* DNS                                                                      */
/* ======================================================================= */
static int dns_skip_name(const unsigned char* msg, unsigned int len, unsigned int* pos) {
    unsigned int p = *pos;
    for (unsigned int guard = 0; guard < 128u; guard++) {
        if (p >= len) return -1;
        unsigned int c = msg[p];
        if (c == 0u) { *pos = p + 1u; return 0; }
        if ((c & 0xC0u) == 0xC0u) {
            if (p + 1u >= len) return -1;
            *pos = p + 2u;
            return 0;
        }
        if (c & 0xC0u) return -1;
        p += 1u + c;
    }
    return -1;
}

static void net_handle_dns(const unsigned char* msg, unsigned int len) {
    if (g_dns_state != 1 || len < 12u) return;
    if (net_get16(msg) != g_dns_id) return;
    unsigned int flags = net_get16(msg + 2);
    if (!(flags & 0x8000u)) return; /* not a response */
    unsigned int rcode = flags & 0x000Fu;
    if (rcode == 3u) { g_dns_state = 3; return; }
    if (rcode != 0u) { g_dns_state = 4; return; }

    unsigned int qd = net_get16(msg + 4);
    unsigned int an = net_get16(msg + 6);
    unsigned int pos = 12u;
    for (unsigned int i = 0; i < qd; i++) {
        if (dns_skip_name(msg, len, &pos) != 0 || pos + 4u > len) { g_dns_state = 4; return; }
        pos += 4u;
    }
    for (unsigned int i = 0; i < an; i++) {
        if (dns_skip_name(msg, len, &pos) != 0 || pos + 10u > len) break;
        unsigned int type = net_get16(msg + pos);
        unsigned int cls = net_get16(msg + pos + 2);
        unsigned int ttl = net_get32(msg + pos + 4);
        unsigned int rdlen = net_get16(msg + pos + 8);
        pos += 10u;
        if (pos + rdlen > len) break;
        if (type == 1u && cls == 1u && rdlen == 4u) {
            g_dns_answer = net_get32(msg + pos);
            g_dns_ttl = ttl;
            g_dns_state = 2;
            return;
        }
        pos += rdlen; /* CNAME and others: the A record follows */
    }
    g_dns_state = 3; /* name exists but has no IPv4 address */
}

static int net_streq(const char* a, const char* b) {
    return strncmp(a, b, DNS_NAME_MAX + 1u) == 0;
}

static int parse_dotted_quad(const char* s, unsigned int* out) {
    unsigned int ip = 0;
    for (int part = 0; part < 4; part++) {
        unsigned int v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (unsigned int)(*s - '0');
            if (++digits > 3 || v > 255u) return -1;
            s++;
        }
        if (digits == 0) return -1;
        ip = (ip << 8) | v;
        if (part < 3) {
            if (*s != '.') return -1;
            s++;
        }
    }
    if (*s != '\0') return -1;
    *out = ip;
    return 0;
}

static int dns_cache_lookup(const char* name, unsigned int* out) {
    if (!g_dns_cache) return -1;
    unsigned int now = idt_get_millis();
    for (unsigned int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (g_dns_cache[i].valid && net_streq(g_dns_cache[i].name, name)) {
            if ((int)(now - g_dns_cache[i].expires_ms) >= 0) {
                g_dns_cache[i].valid = 0;
                return -1;
            }
            *out = g_dns_cache[i].ip;
            return 0;
        }
    }
    return -1;
}

static void dns_cache_store(const char* name, unsigned int ip, unsigned int ttl_s) {
    if (!g_dns_cache) return;
    unsigned int slot = 0;
    unsigned int now = idt_get_millis();
    for (unsigned int i = 0; i < DNS_CACHE_SIZE; i++) {
        if (!g_dns_cache[i].valid) { slot = i; break; }
        if ((int)(g_dns_cache[i].expires_ms - g_dns_cache[slot].expires_ms) < 0) slot = i;
    }
    if (ttl_s < 30u) ttl_s = 30u;
    if (ttl_s > 3600u) ttl_s = 3600u;
    unsigned int n = (unsigned int)strlen(name);
    memcpy(g_dns_cache[slot].name, name, n + 1u);
    g_dns_cache[slot].ip = ip;
    g_dns_cache[slot].expires_ms = now + ttl_s * 1000u;
    g_dns_cache[slot].valid = 1;
}

static int dns_query(const char* name, unsigned int* out) {
    unsigned char q[12 + DNS_NAME_MAX + 2 + 4];
    memset(q, 0, 12u);
    g_dns_id = (unsigned short)(net_random32() | 1u);
    net_put16(q, g_dns_id);
    net_put16(q + 2, 0x0100u); /* recursion desired */
    net_put16(q + 4, 1u);
    unsigned int pos = 12u;
    const char* label = name;
    while (*label) {
        const char* dot = label;
        while (*dot && *dot != '.') dot++;
        unsigned int n = (unsigned int)(dot - label);
        if (n == 0 || n > 63u) return -NET_EINVAL;
        q[pos++] = (unsigned char)n;
        memcpy(q + pos, label, n);
        pos += n;
        label = *dot ? dot + 1 : dot;
    }
    q[pos++] = 0;
    net_put16(q + pos, 1u);     /* type A */
    net_put16(q + pos + 2, 1u); /* class IN */
    pos += 4u;

    unsigned int server = g_dns ? g_dns : 0x08080808u;
    int r = net_prepare_route(server);
    if (r != 0) return r;
    g_dns_server = server;

    for (int attempt = 0; attempt < 3; attempt++) {
        g_dns_port = (unsigned short)(49152u + (net_random32() % 16000u));
        g_dns_state = 1;
        if (net_udp_output(net_source_for(server), server, g_dns_port, 53u, q, pos) != 0) {
            net_wait_ms(100u);
            continue;
        }
        unsigned int start = idt_get_millis();
        while (g_dns_state == 1 && idt_get_millis() - start < 2000u) {
            net_poll();
            if (g_dns_state != 1) break;
            net_wait_ms(2u);
        }
        if (g_dns_state == 2) {
            *out = g_dns_answer;
            dns_cache_store(name, g_dns_answer, g_dns_ttl);
            g_dns_state = 0;
            return 0;
        }
        if (g_dns_state == 3) { g_dns_state = 0; return -NET_ENOENT; }
        if (g_dns_state == 4) { g_dns_state = 0; return -NET_EAGAIN; }
    }
    g_dns_state = 0;
    return -NET_ETIMEDOUT;
}

int net_resolve(const char* name, unsigned int* out_ip) {
    if (!name || !out_ip) return -NET_EINVAL;
    char host[DNS_NAME_MAX + 1];
    unsigned int n = 0;
    while (name[n]) {
        if (n >= DNS_NAME_MAX) return -NET_EINVAL;
        char c = name[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_'))
            return -NET_EINVAL;
        host[n++] = c;
    }
    while (n > 0 && host[n - 1] == '.') n--;
    host[n] = '\0';
    if (n == 0) return -NET_EINVAL;

    if (parse_dotted_quad(host, out_ip) == 0) return 0;
    if (net_streq(host, "localhost") || net_streq(host, "localhost.localdomain")) {
        *out_ip = NET_LOOPBACK;
        return 0;
    }

    unsigned int flags = net_lock();
    int result;
    if (dns_cache_lookup(host, out_ip) == 0) {
        result = 0;
    } else if (!g_drv || g_ip == 0) {
        result = -NET_ENETDOWN;
    } else {
        while (g_dns_busy) net_wait_ms(5u);
        g_dns_busy = 1;
        result = dns_query(host, out_ip);
        g_dns_busy = 0;
    }
    net_unlock(flags);
    return result;
}

/* ======================================================================= */
/* Input                                                                    */
/* ======================================================================= */
static void net_handle_udp(unsigned int src, unsigned int dst, const unsigned char* ip_hdr,
                           unsigned int ip_len, const unsigned char* pkt, unsigned int len) {
    if (len < 8u) return;
    unsigned int udp_len = net_get16(pkt + 4);
    if (udp_len < 8u || udp_len > len) return;
    if (net_get16(pkt + 6) != 0) {
        unsigned int sum = net_pseudo_sum(src, dst, IP_PROTO_UDP, udp_len);
        if (net_csum_fold(net_csum_add(sum, pkt, udp_len)) != 0) return;
    }
    unsigned short sport = net_get16(pkt);
    unsigned short dport = net_get16(pkt + 2);
    const unsigned char* data = pkt + 8;
    unsigned int dlen = udp_len - 8u;

    if (dport == 68u && sport == 67u) {
        net_handle_dhcp_packet(data, dlen);
        return;
    }
    if (g_dns_state == 1 && dport == g_dns_port && sport == 53u && src == g_dns_server) {
        net_handle_dns(data, dlen);
        return;
    }
    if (udp_socket_input(src, dst, sport, dport, data, dlen) != 0 &&
        !net_is_broadcast(dst) && dst != 0xFFFFFFFFu) {
        icmp_send_error(ICMP_DEST_UNREACH, 3u, ip_hdr, ip_len); /* port unreachable */
    }
}

static void net_handle_ipv4(const unsigned char* pkt, unsigned int len, int from_loopback) {
    if (len < 20u || (pkt[0] >> 4) != 4u) return;
    unsigned int ihl = (unsigned int)(pkt[0] & 0x0Fu) * 4u;
    if (ihl < 20u || ihl > len) return;
    unsigned int total = net_get16(pkt + 2);
    if (total < ihl || total > len) return;
    if (net_csum_fold(net_csum_add(0, pkt, ihl)) != 0) return;
    if (net_get16(pkt + 6) & 0x3FFFu) return; /* fragments are not reassembled */

    unsigned int src = net_get32(pkt + 12);
    unsigned int dst = net_get32(pkt + 16);
    if (!from_loopback) {
        if (net_is_loopback(dst) || net_is_loopback(src)) return; /* martian */
        if (g_ip != 0 && dst != g_ip && !net_is_broadcast(dst)) return;
    }

    const unsigned char* payload = pkt + ihl;
    unsigned int plen = total - ihl;
    switch (pkt[9]) {
        case IP_PROTO_ICMP: net_handle_icmp(src, dst, pkt[8], payload, plen); break;
        case IP_PROTO_UDP:  net_handle_udp(src, dst, pkt, total, payload, plen); break;
        case IP_PROTO_TCP:  tcp_input(src, dst, payload, plen); break;
        default: break;
    }
}

void net_poll(void) {
    unsigned int flags = net_lock();
    if (g_poll_depth || !g_rx_frame) {
        net_unlock(flags);
        return;
    }
    g_poll_depth = 1;

    for (unsigned int guard = 0; guard < 4u * LOOPBACK_SLOTS && g_loop_count; guard++) {
        loop_pkt_t* slot = &g_loop[g_loop_head];
        unsigned int len = slot->len;
        memcpy(g_loop_rx, slot->data, len);
        g_loop_head = (g_loop_head + 1u) % LOOPBACK_SLOTS;
        g_loop_count--;
        net_handle_ipv4(g_loop_rx, len, 1);
    }

    if (g_drv && g_drv->receive_frame) {
        for (unsigned int i = 0; i < 128u; i++) {
            int len = g_drv->receive_frame(g_rx_frame, NET_FRAME_MAX);
            if (len <= 0) break;
            g_rx_packets++;
            if ((unsigned int)len < ETH_HDR_LEN) continue;
            unsigned int etype = net_get16(g_rx_frame + 12);
            const unsigned char* payload = g_rx_frame + ETH_HDR_LEN;
            unsigned int plen = (unsigned int)len - ETH_HDR_LEN;
            if (etype == ETH_TYPE_ARP) net_handle_arp(payload, plen);
            else if (etype == ETH_TYPE_IPV4) net_handle_ipv4(payload, plen, 0);
        }
    }

    netsock_timers(idt_get_millis());

    /* Replies generated while handling loopback traffic. */
    for (unsigned int guard = 0; guard < 4u * LOOPBACK_SLOTS && g_loop_count; guard++) {
        loop_pkt_t* slot = &g_loop[g_loop_head];
        unsigned int len = slot->len;
        memcpy(g_loop_rx, slot->data, len);
        g_loop_head = (g_loop_head + 1u) % LOOPBACK_SLOTS;
        g_loop_count--;
        net_handle_ipv4(g_loop_rx, len, 1);
    }

    g_poll_depth = 0;
    net_unlock(flags);
}

/* ======================================================================= */
/* Public API                                                               */
/* ======================================================================= */
int net_udp_send(unsigned int dst_ip, unsigned short src_port, unsigned short dst_port,
                 const unsigned char* payload, unsigned int len) {
    int r = net_prepare_route(dst_ip);
    if (r != 0) return r;
    unsigned int flags = net_lock();
    r = net_udp_output(net_source_for(net_normalize_dst(dst_ip)), dst_ip, src_port, dst_port,
                       payload, len);
    net_unlock(flags);
    return r;
}

int net_ping_ex(unsigned int dst_ip, unsigned short seq, unsigned int timeout_ms,
                net_ping_result_t* result) {
    dst_ip = net_normalize_dst(dst_ip);
    if (!net_is_local_addr(dst_ip) && (!g_drv || g_ip == 0)) return -NET_ENETDOWN;

    unsigned int flags = net_lock();
    while (g_ping_busy) net_wait_ms(5u);
    g_ping_busy = 1;

    int rc = net_prepare_route(dst_ip);
    if (rc == 0) {
        unsigned char pkt[64];
        static unsigned short id_counter;
        if (id_counter == 0) id_counter = (unsigned short)(net_random32() | 1u);
        g_ping_id = ++id_counter;
        g_ping_seq = seq;
        g_ping_dst = dst_ip;
        memset(&g_ping_result, 0, sizeof(g_ping_result));
        g_ping_done = 0;

        pkt[0] = ICMP_ECHO_REQUEST;
        pkt[1] = 0;
        net_put16(pkt + 2, 0);
        net_put16(pkt + 4, g_ping_id);
        net_put16(pkt + 6, seq);
        for (unsigned int i = 8; i < sizeof(pkt); i++) pkt[i] = (unsigned char)i;
        net_store_csum(pkt + 2, net_csum_add(0, pkt, sizeof(pkt)));

        unsigned int start = idt_get_millis();
        rc = net_ip_output(net_source_for(dst_ip), dst_ip, IP_PROTO_ICMP, pkt, sizeof(pkt));
        if (rc == 0) {
            rc = -NET_ETIMEDOUT;
            while (idt_get_millis() - start < timeout_ms) {
                net_poll();
                if (g_ping_done) {
                    g_ping_result.rtt_ms = idt_get_millis() - start;
                    if (result) *result = g_ping_result;
                    rc = 0;
                    break;
                }
                net_wait_ms(1u);
            }
        } else if (rc == -NET_EAGAIN) {
            rc = -NET_EHOSTUNREACH;
        }
        g_ping_done = 1; /* ignore late replies */
    }

    g_ping_busy = 0;
    net_unlock(flags);
    return rc;
}

int net_ping(unsigned int dst_ip, unsigned short seq, unsigned int timeout_ms,
             unsigned int* rtt_ms_out) {
    net_ping_result_t r;
    if (net_ping_ex(dst_ip, seq, timeout_ms, &r) != 0 || r.status != 0) return -1;
    if (rtt_ms_out) *rtt_ms_out = r.rtt_ms;
    return 0;
}

int net_set_config(unsigned int ip, unsigned int netmask, unsigned int gateway) {
    if (!g_drv) return -1;
    unsigned int flags = net_lock();
    g_ip = ip;
    g_netmask = netmask;
    g_gateway = gateway;
    memset(g_arp_cache, 0, sizeof(g_arp_cache));
    net_unlock(flags);
    return 0;
}

int net_set_dns(unsigned int dns) {
    unsigned int flags = net_lock();
    g_dns = dns;
    memset(g_dns_cache, 0, DNS_CACHE_SIZE * sizeof(dns_entry_t));
    net_unlock(flags);
    return 0;
}

int net_is_available(void) {
    return g_drv != (void*)0;
}

int net_get_info(net_info_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!g_drv) return -1;
    out->available = 1;
    out->link_up = g_drv->link_up ? g_drv->link_up() : 0;
    memcpy(out->mac, g_mac, 6u);
    out->ip = g_ip;
    out->netmask = g_netmask;
    out->gateway = g_gateway;
    out->dns = g_dns;
    out->rx_packets = g_rx_packets;
    out->tx_packets = g_tx_packets;
    memcpy(out->hw_name, g_drv->hardware_name, sizeof(out->hw_name));
    out->hw_name[sizeof(out->hw_name) - 1u] = '\0';
    return 0;
}

void net_init(void) {
    memset(g_arp_cache, 0, sizeof(g_arp_cache));
    g_loop = (loop_pkt_t*)calloc(LOOPBACK_SLOTS, sizeof(loop_pkt_t));
    g_dns_cache = (dns_entry_t*)calloc(DNS_CACHE_SIZE, sizeof(dns_entry_t));
    g_rx_frame = (unsigned char*)malloc(NET_FRAME_MAX);
    g_tx_frame = (unsigned char*)malloc(NET_FRAME_MAX);
    g_loop_rx = (unsigned char*)malloc(NET_IP_MAX);
    g_tx_ip = (unsigned char*)malloc(NET_IP_MAX);
    g_icmp_reply = (unsigned char*)malloc(NET_IP_MAX);
    g_udp_out = (unsigned char*)malloc(NET_IP_MAX);
    if (!g_loop || !g_dns_cache || !g_rx_frame || !g_tx_frame || !g_loop_rx || !g_tx_ip ||
        !g_icmp_reply || !g_udp_out) {
        print_color_string("[NET] Out of memory; networking disabled.\n", VGA_RED);
        g_rx_frame = 0;
        g_tx_ip = 0;
        g_udp_out = 0;
        return;
    }
    netsock_init();
    g_drv = modload_get_net_driver();
    if (!g_drv) {
        print_string("[NET] No network driver loaded; loopback only.\n");
        return;
    }
    if (g_drv->get_mac) g_drv->get_mac(g_mac);

    print_string("[NET] Network interface ready: ");
    print_string(g_drv->hardware_name);
    print_string("\n");

    if (g_drv->link_up && g_drv->link_up()) {
        if (net_dhcp() == 0) {
            print_color_string("[NET] DHCP lease acquired.\n", VGA_GREEN);
        } else {
            print_color_string("[NET] DHCP timed out; use 'ifconfig' or 'dhcp'.\n", VGA_YELLOW);
        }
    }
}
