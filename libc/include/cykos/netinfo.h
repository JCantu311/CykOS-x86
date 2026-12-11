/* The network interface's state, as the kernel reports it (SYS_NET_INFO).
 * Programs normally use getifaddrs() (ifaddrs.h); this adds what it cannot
 * say: the link, gateway, DNS server, hardware and packet counts. */
#ifndef _CYKOS_NETINFO_H
#define _CYKOS_NETINFO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The interface's name in getifaddrs() and if_nameindex(). */
#define CYK_NET_IFNAME "eth0"

typedef struct {
    uint32_t link_up;      /* the cable (or virtual link) is connected */
    uint8_t mac[6];
    uint8_t reserved[2];
    uint32_t ip;           /* host byte order (0x0A00020F is 10.0.2.15); 0 until DHCP answers */
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint32_t rx_packets, tx_packets;
    char hardware[32];     /* the network card, NUL-terminated */
} cyk_net_info_t;

/* Fills *info; 0, or -1 with errno ENODEV when there is no network card. */
int cyk_net_get_info(cyk_net_info_t* info);

#ifdef __cplusplus
}
#endif

#endif
