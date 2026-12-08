#ifndef _NETINET_IN_H
#define _NETINET_IN_H

#include <stdint.h>
#include <sys/socket.h>

typedef uint32_t in_addr_t;
typedef uint16_t in_port_t;

struct in_addr {
    in_addr_t s_addr; /* network byte order */
};

struct sockaddr_in {
    sa_family_t    sin_family;
    in_port_t      sin_port;   /* network byte order */
    struct in_addr sin_addr;
    unsigned char  sin_zero[8];
};

/* IPv6 types are declared so portable programs compile; CykOS sockets are
 * IPv4 only and reject AF_INET6. */
struct in6_addr {
    unsigned char s6_addr[16];
};

struct sockaddr_in6 {
    sa_family_t     sin6_family;
    in_port_t       sin6_port;
    uint32_t        sin6_flowinfo;
    struct in6_addr sin6_addr;
    uint32_t        sin6_scope_id;
};

#define IPPROTO_IP    0
#define IPPROTO_ICMP  1
#define IPPROTO_TCP   6
#define IPPROTO_UDP   17
#define IPPROTO_IPV6  41
#define IPPROTO_RAW   255

#define INADDR_ANY       ((in_addr_t)0x00000000)
#define INADDR_BROADCAST ((in_addr_t)0xFFFFFFFF)
#define INADDR_NONE      ((in_addr_t)0xFFFFFFFF)
#define INADDR_LOOPBACK  ((in_addr_t)0x7F000001) /* host byte order, as in POSIX */

#define IN_CLASSD(a)     ((((in_addr_t)(a)) & 0xF0000000) == 0xE0000000)
#define IN_MULTICAST(a)  IN_CLASSD(a)

#define IN6ADDR_ANY_INIT      { { 0 } }
#define IN6ADDR_LOOPBACK_INIT { { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1 } }

#define IN6_IS_ADDR_UNSPECIFIED(a) \
    (((const uint32_t*)(a))[0] == 0 && ((const uint32_t*)(a))[1] == 0 && \
     ((const uint32_t*)(a))[2] == 0 && ((const uint32_t*)(a))[3] == 0)

#define IN6_IS_ADDR_LOOPBACK(a) \
    (((const uint32_t*)(a))[0] == 0 && ((const uint32_t*)(a))[1] == 0 && \
     ((const uint32_t*)(a))[2] == 0 && ((const uint32_t*)(a))[3] == htonl(1))

#define IN6_IS_ADDR_MULTICAST(a) (((const uint8_t*)(a))[0] == 0xFF)
#define IN6_IS_ADDR_LINKLOCAL(a) \
    ((((const uint8_t*)(a))[0] == 0xFE) && ((((const uint8_t*)(a))[1] & 0xC0) == 0x80))
#define IN6_IS_ADDR_SITELOCAL(a) \
    ((((const uint8_t*)(a))[0] == 0xFE) && ((((const uint8_t*)(a))[1] & 0xC0) == 0xC0))
#define IN6_IS_ADDR_V4MAPPED(a) \
    (((const uint32_t*)(a))[0] == 0 && ((const uint32_t*)(a))[1] == 0 && \
     ((const uint32_t*)(a))[2] == htonl(0xFFFF))

#define IN6_IS_ADDR_MC_NODELOCAL(a) \
    (IN6_IS_ADDR_MULTICAST(a) && ((((const uint8_t*)(a))[1] & 0x0F) == 0x01))
#define IN6_IS_ADDR_MC_LINKLOCAL(a) \
    (IN6_IS_ADDR_MULTICAST(a) && ((((const uint8_t*)(a))[1] & 0x0F) == 0x02))
#define IN6_IS_ADDR_MC_SITELOCAL(a) \
    (IN6_IS_ADDR_MULTICAST(a) && ((((const uint8_t*)(a))[1] & 0x0F) == 0x05))
#define IN6_IS_ADDR_MC_ORGLOCAL(a) \
    (IN6_IS_ADDR_MULTICAST(a) && ((((const uint8_t*)(a))[1] & 0x0F) == 0x08))
#define IN6_IS_ADDR_MC_GLOBAL(a) \
    (IN6_IS_ADDR_MULTICAST(a) && ((((const uint8_t*)(a))[1] & 0x0F) == 0x0E))

#define INET_ADDRSTRLEN  16
#define INET6_ADDRSTRLEN 46

#define IP_TOS            1
#define IP_TTL            2
#define IP_MULTICAST_IF   32
#define IP_MULTICAST_TTL  33
#define IP_MULTICAST_LOOP 34
#define IP_ADD_MEMBERSHIP 35
#define IP_DROP_MEMBERSHIP 36

#define IPV6_UNICAST_HOPS   16
#define IPV6_MULTICAST_IF   17
#define IPV6_MULTICAST_HOPS 18
#define IPV6_MULTICAST_LOOP 19
#define IPV6_ADD_MEMBERSHIP 20
#define IPV6_DROP_MEMBERSHIP 21
#define IPV6_JOIN_GROUP     IPV6_ADD_MEMBERSHIP
#define IPV6_LEAVE_GROUP    IPV6_DROP_MEMBERSHIP
#define IPV6_V6ONLY         26

struct ip_mreq {
    struct in_addr imr_multiaddr;
    struct in_addr imr_interface;
};

struct ipv6_mreq {
    struct in6_addr ipv6mr_multiaddr;
    unsigned int    ipv6mr_interface;
};

static inline uint16_t __cykos_bswap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint32_t __cykos_bswap32(uint32_t v) {
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
}

#ifdef __cplusplus
extern "C" {
#endif
extern const struct in6_addr in6addr_any;
extern const struct in6_addr in6addr_loopback;
uint16_t htons(uint16_t v);
uint16_t ntohs(uint16_t v);
uint32_t htonl(uint32_t v);
uint32_t ntohl(uint32_t v);
#ifdef __cplusplus
}
#endif

/* i386 is little-endian. */
#define htons(v) __cykos_bswap16((uint16_t)(v))
#define ntohs(v) __cykos_bswap16((uint16_t)(v))
#define htonl(v) __cykos_bswap32((uint32_t)(v))
#define ntohl(v) __cykos_bswap32((uint32_t)(v))

#endif /* _NETINET_IN_H */
