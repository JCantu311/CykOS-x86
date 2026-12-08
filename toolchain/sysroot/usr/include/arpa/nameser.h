#ifndef _ARPA_NAMESER_H
#define _ARPA_NAMESER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <sys/types.h>

#define NS_PACKETSZ     512
#define NS_MAXDNAME     1025
#define NS_MAXMSG       65535
#define NS_MAXCDNAME    255
#define NS_MAXLABEL     63
#define NS_HFIXEDSZ     12
#define NS_QFIXEDSZ     4
#define NS_RRFIXEDSZ    10
#define NS_INT32SZ      4
#define NS_INT16SZ      2
#define NS_INT8SZ       1
#define NS_INADDRSZ     4
#define NS_IN6ADDRSZ    16
#define NS_CMPRSFLGS    0xc0
#define NS_DEFAULTPORT  53

typedef enum __ns_class {
    ns_c_invalid = 0,
    ns_c_in      = 1,
    ns_c_2       = 2,
    ns_c_chaos   = 3,
    ns_c_hs      = 4,
    ns_c_none    = 254,
    ns_c_any     = 255,
    ns_c_max     = 65536
} ns_class;

typedef enum __ns_type {
    ns_t_invalid = 0,
    ns_t_a       = 1,
    ns_t_ns      = 2,
    ns_t_cname   = 5,
    ns_t_soa     = 6,
    ns_t_ptr     = 12,
    ns_t_hinfo   = 13,
    ns_t_mx      = 15,
    ns_t_txt     = 16,
    ns_t_aaaa    = 28,
    ns_t_srv     = 33,
    ns_t_opt     = 41,
    ns_t_axfr    = 252,
    ns_t_any     = 255,
    ns_t_max     = 65536
} ns_type;

#define C_IN    ns_c_in
#define C_CHAOS ns_c_chaos
#define C_HS    ns_c_hs
#define C_NONE  ns_c_none
#define C_ANY   ns_c_any

#define T_A     ns_t_a
#define T_NS    ns_t_ns
#define T_CNAME ns_t_cname
#define T_SOA   ns_t_soa
#define T_PTR   ns_t_ptr
#define T_HINFO ns_t_hinfo
#define T_MX    ns_t_mx
#define T_TXT   ns_t_txt
#define T_AAAA  ns_t_aaaa
#define T_SRV   ns_t_srv
#define T_OPT   ns_t_opt
#define T_AXFR  ns_t_axfr
#define T_ANY   ns_t_any

#define PACKETSZ    NS_PACKETSZ
#define MAXDNAME    NS_MAXDNAME
#define MAXCDNAME   NS_MAXCDNAME
#define MAXLABEL    NS_MAXLABEL
#define HFIXEDSZ    NS_HFIXEDSZ
#define QFIXEDSZ    NS_QFIXEDSZ
#define RRFIXEDSZ   NS_RRFIXEDSZ
#define INDIR_MASK  NS_CMPRSFLGS

typedef struct {
    unsigned id : 16;
    unsigned rd : 1;
    unsigned tc : 1;
    unsigned aa : 1;
    unsigned opcode : 4;
    unsigned qr : 1;
    unsigned rcode : 4;
    unsigned cd : 1;
    unsigned ad : 1;
    unsigned unused : 1;
    unsigned ra : 1;
    unsigned qdcount : 16;
    unsigned ancount : 16;
    unsigned nscount : 16;
    unsigned arcount : 16;
} HEADER;

#define NS_GET16(s, cp) do { \
    const uint8_t* t_cp = (const uint8_t*)(cp); \
    (s) = ((uint16_t)t_cp[0] << 8) | ((uint16_t)t_cp[1]); \
    (cp) += NS_INT16SZ; \
} while (0)

#define NS_GET32(l, cp) do { \
    const uint8_t* t_cp = (const uint8_t*)(cp); \
    (l) = ((uint32_t)t_cp[0] << 24) | ((uint32_t)t_cp[1] << 16) \
        | ((uint32_t)t_cp[2] << 8)  | ((uint32_t)t_cp[3]); \
    (cp) += NS_INT32SZ; \
} while (0)

#define NS_PUT16(s, cp) do { \
    uint16_t t_s = (uint16_t)(s); \
    uint8_t* t_cp = (uint8_t*)(cp); \
    *t_cp++ = (uint8_t)(t_s >> 8); \
    *t_cp   = (uint8_t)t_s; \
    (cp) += NS_INT16SZ; \
} while (0)

#define NS_PUT32(l, cp) do { \
    uint32_t t_l = (uint32_t)(l); \
    uint8_t* t_cp = (uint8_t*)(cp); \
    *t_cp++ = (uint8_t)(t_l >> 24); \
    *t_cp++ = (uint8_t)(t_l >> 16); \
    *t_cp++ = (uint8_t)(t_l >> 8); \
    *t_cp   = (uint8_t)t_l; \
    (cp) += NS_INT32SZ; \
} while (0)

#define GETSHORT NS_GET16
#define GETLONG  NS_GET32
#define PUTSHORT NS_PUT16
#define PUTLONG  NS_PUT32

#ifdef __cplusplus
}
#endif

#endif /* _ARPA_NAMESER_H */
