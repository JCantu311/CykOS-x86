#include <net/if.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

unsigned int if_nametoindex(const char* ifname) {
    if (ifname && strcmp(ifname, "lo") == 0) return 1;
    errno = ENODEV;
    return 0;
}

char* if_indextoname(unsigned int ifindex, char* ifname) {
    if (ifindex == 1 && ifname) {
        strcpy(ifname, "lo");
        return ifname;
    }
    errno = ENXIO;
    return NULL;
}

struct if_nameindex* if_nameindex(void) {
    struct if_nameindex* list = (struct if_nameindex*)calloc(1, sizeof(struct if_nameindex));
    if (!list) errno = ENOMEM;
    return list;
}

void if_freenameindex(struct if_nameindex* ptr) {
    if (!ptr) return;
    for (size_t i = 0; ptr[i].if_name; ++i) {
        free(ptr[i].if_name);
    }
    free(ptr);
}
