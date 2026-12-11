/* getifaddrs and the interface index functions, from SYS_NET_INFO. */
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <cykos/netinfo.h>
#include "syscall.h"

int cyk_net_get_info(cyk_net_info_t* info) {
    int r = __syscall1(SYS_NET_INFO, (int)info);
    return r < 0 ? __syscall_fail(r, ENODEV) : 0;
}

/* One interface with its addresses, in one allocation (ifa first, so
 * freeing it frees the block). */
typedef struct {
    struct ifaddrs ifa;
    struct sockaddr_in addr, netmask, broadcast;
    char name[IF_NAMESIZE];
} ifaddrs_block_t;

static void set_in(struct sockaddr_in* sin, uint32_t host_order) {
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_addr.s_addr = htonl(host_order);
}

static struct ifaddrs* new_interface(const char* name, unsigned int flags, uint32_t ip, uint32_t mask) {
    ifaddrs_block_t* b = (ifaddrs_block_t*)calloc(1, sizeof(ifaddrs_block_t));
    if (!b) return 0;
    strncpy(b->name, name, sizeof(b->name) - 1);
    b->ifa.ifa_name = b->name;
    b->ifa.ifa_flags = flags;
    if (ip) {
        set_in(&b->addr, ip);
        set_in(&b->netmask, mask);
        b->ifa.ifa_addr = (struct sockaddr*)&b->addr;
        b->ifa.ifa_netmask = (struct sockaddr*)&b->netmask;
        if (flags & IFF_BROADCAST) {
            set_in(&b->broadcast, (ip & mask) | ~mask);
            b->ifa.ifa_broadaddr = (struct sockaddr*)&b->broadcast;
        }
    }
    return &b->ifa;
}

int getifaddrs(struct ifaddrs** ifap) {
    if (!ifap) {
        errno = EINVAL;
        return -1;
    }
    struct ifaddrs* lo = new_interface("lo", IFF_UP | IFF_LOOPBACK | IFF_RUNNING, 0x7F000001u, 0xFF000000u);
    if (!lo) {
        errno = ENOMEM;
        return -1;
    }
    cyk_net_info_t info;
    if (cyk_net_get_info(&info) == 0) {
        unsigned int flags = IFF_UP | IFF_BROADCAST | IFF_MULTICAST | (info.link_up ? IFF_RUNNING : 0u);
        lo->ifa_next = new_interface(CYK_NET_IFNAME, flags, info.ip, info.netmask);
        if (!lo->ifa_next) {
            free(lo);
            errno = ENOMEM;
            return -1;
        }
    }
    *ifap = lo;
    return 0;
}

void freeifaddrs(struct ifaddrs* ifa) {
    while (ifa) {
        struct ifaddrs* next = ifa->ifa_next;
        free(ifa);
        ifa = next;
    }
}

static int have_card(void) {
    cyk_net_info_t info;
    int saved = errno;
    int r = cyk_net_get_info(&info) == 0;
    errno = saved;
    return r;
}

unsigned int if_nametoindex(const char* ifname) {
    if (ifname && strcmp(ifname, "lo") == 0) return 1;
    if (ifname && strcmp(ifname, CYK_NET_IFNAME) == 0 && have_card()) return 2;
    errno = ENODEV;
    return 0;
}

char* if_indextoname(unsigned int ifindex, char* ifname) {
    const char* name = ifindex == 1 ? "lo" : ifindex == 2 && have_card() ? CYK_NET_IFNAME : 0;
    if (!name || !ifname) {
        errno = ENXIO;
        return NULL;
    }
    strcpy(ifname, name);
    return ifname;
}

struct if_nameindex* if_nameindex(void) {
    int count = have_card() ? 2 : 1;
    struct if_nameindex* list = (struct if_nameindex*)calloc((size_t)count + 1, sizeof(struct if_nameindex));
    if (!list) {
        errno = ENOMEM;
        return NULL;
    }
    for (int i = 0; i < count; i++) {
        list[i].if_index = (unsigned int)i + 1;
        list[i].if_name = strdup(i == 0 ? "lo" : CYK_NET_IFNAME);
        if (!list[i].if_name) {
            if_freenameindex(list);
            errno = ENOMEM;
            return NULL;
        }
    }
    return list;
}

void if_freenameindex(struct if_nameindex* ptr) {
    if (!ptr) return;
    for (size_t i = 0; ptr[i].if_name; ++i) {
        free(ptr[i].if_name);
    }
    free(ptr);
}
