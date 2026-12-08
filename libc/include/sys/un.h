#ifndef _SYS_UN_H
#define _SYS_UN_H

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/socket.h>

/* AF_UNIX addresses: a path (names are case-insensitive, like files, and
 * exist only while a socket is bound to them), or with sun_path[0] == 0 an
 * abstract name of addrlen - sizeof(sa_family_t) - 1 bytes. */
struct sockaddr_un {
    sa_family_t sun_family;   /* AF_UNIX */
    char        sun_path[108];
};

#ifdef __cplusplus
}
#endif

#endif /* _SYS_UN_H */
