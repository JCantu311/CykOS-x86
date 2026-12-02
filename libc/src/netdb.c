/* Name and service lookup. Host names are resolved by the kernel's DNS
 * resolver (which also understands dotted quads and "localhost"). */
#include <netdb.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syscall.h"

#define SYS_NET_RESOLVE 233

int h_errno;

static int resolve_name(const char* name, struct in_addr* out) {
    unsigned char ip[4];
    int r = __syscall2(SYS_NET_RESOLVE, (int)name, (int)ip);
    if (r < 0) return r;
    memcpy(&out->s_addr, ip, 4);
    return 0;
}

struct hostent* gethostbyname(const char* name) {
    static struct hostent he;
    static char hname[256];
    static struct in_addr addr;
    static char* addr_list[2];
    static char* aliases[1];
    if (!name) { h_errno = HOST_NOT_FOUND; return 0; }
    int r = resolve_name(name, &addr);
    if (r < 0) {
        h_errno = (r == -ENOENT || r == -EINVAL) ? HOST_NOT_FOUND : TRY_AGAIN;
        return 0;
    }
    strncpy(hname, name, sizeof(hname) - 1);
    hname[sizeof(hname) - 1] = '\0';
    addr_list[0] = (char*)&addr;
    addr_list[1] = 0;
    aliases[0] = 0;
    he.h_name = hname;
    he.h_aliases = aliases;
    he.h_addrtype = AF_INET;
    he.h_length = 4;
    he.h_addr_list = addr_list;
    return &he;
}

struct hostent* gethostbyaddr(const void* addr, socklen_t len, int type) {
    static struct hostent he;
    static char hname[INET_ADDRSTRLEN];
    static struct in_addr a;
    static char* addr_list[2];
    static char* aliases[1];
    if (type != AF_INET || len < 4) { h_errno = HOST_NOT_FOUND; return 0; }
    memcpy(&a, addr, 4);
    inet_ntop(AF_INET, &a, hname, sizeof(hname));
    addr_list[0] = (char*)&a;
    addr_list[1] = 0;
    aliases[0] = 0;
    he.h_name = hname;
    he.h_aliases = aliases;
    he.h_addrtype = AF_INET;
    he.h_length = 4;
    he.h_addr_list = addr_list;
    return &he;
}

static const struct { const char* name; int port; const char* proto; } g_services[] = {
    { "ftp", 21, "tcp" }, { "ssh", 22, "tcp" }, { "telnet", 23, "tcp" },
    { "smtp", 25, "tcp" }, { "domain", 53, "udp" }, { "domain", 53, "tcp" },
    { "gopher", 70, "tcp" }, { "finger", 79, "tcp" }, { "http", 80, "tcp" },
    { "www", 80, "tcp" }, { "pop3", 110, "tcp" }, { "nntp", 119, "tcp" },
    { "ntp", 123, "udp" }, { "imap", 143, "tcp" }, { "https", 443, "tcp" },
    { "imaps", 993, "tcp" }, { "pop3s", 995, "tcp" }, { "socks", 1080, "tcp" },
    { "http-alt", 8080, "tcp" },
};
#define SERVICE_COUNT (int)(sizeof(g_services) / sizeof(g_services[0]))

static struct servent* make_servent(int i) {
    static struct servent se;
    static char* aliases[1];
    aliases[0] = 0;
    se.s_name = (char*)g_services[i].name;
    se.s_aliases = aliases;
    se.s_port = htons((uint16_t)g_services[i].port);
    se.s_proto = (char*)g_services[i].proto;
    return &se;
}

struct servent* getservbyname(const char* name, const char* proto) {
    for (int i = 0; i < SERVICE_COUNT; i++) {
        if (strcmp(g_services[i].name, name) == 0 &&
            (!proto || strcmp(g_services[i].proto, proto) == 0)) return make_servent(i);
    }
    return 0;
}

struct servent* getservbyport(int port, const char* proto) {
    for (int i = 0; i < SERVICE_COUNT; i++) {
        if (htons((uint16_t)g_services[i].port) == (uint16_t)port &&
            (!proto || strcmp(g_services[i].proto, proto) == 0)) return make_servent(i);
    }
    return 0;
}

struct protoent* getprotobyname(const char* name) {
    static struct protoent pe;
    static char* aliases[1];
    static const struct { const char* n; int p; } protos[] = {
        { "ip", 0 }, { "icmp", 1 }, { "tcp", 6 }, { "udp", 17 } };
    for (unsigned int i = 0; i < sizeof(protos) / sizeof(protos[0]); i++) {
        if (strcmp(protos[i].n, name) == 0) {
            aliases[0] = 0;
            pe.p_name = (char*)protos[i].n;
            pe.p_aliases = aliases;
            pe.p_proto = protos[i].p;
            return &pe;
        }
    }
    return 0;
}

static int parse_port(const char* service, int socktype, int numeric_only, int* port) {
    if (!service || !*service) { *port = 0; return 0; }
    char* end;
    long v = strtol(service, &end, 10);
    if (*end == '\0') {
        if (v < 0 || v > 65535) return EAI_SERVICE;
        *port = (int)v;
        return 0;
    }
    if (numeric_only) return EAI_NONAME;
    struct servent* se = getservbyname(service, socktype == SOCK_DGRAM ? "udp" : "tcp");
    if (!se) se = getservbyname(service, 0);
    if (!se) return EAI_SERVICE;
    *port = ntohs((uint16_t)se->s_port);
    return 0;
}

static struct addrinfo* make_ai(struct in_addr addr, int port, int socktype, int protocol,
                                const char* canon) {
    struct addrinfo* ai = (struct addrinfo*)calloc(1, sizeof(*ai) + sizeof(struct sockaddr_in));
    if (!ai) return 0;
    struct sockaddr_in* sin = (struct sockaddr_in*)(ai + 1);
    sin->sin_family = AF_INET;
    sin->sin_port = htons((uint16_t)port);
    sin->sin_addr = addr;
    ai->ai_family = AF_INET;
    ai->ai_socktype = socktype;
    ai->ai_protocol = protocol ? protocol : (socktype == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
    ai->ai_addrlen = sizeof(struct sockaddr_in);
    ai->ai_addr = (struct sockaddr*)sin;
    if (canon) {
        size_t n = strlen(canon) + 1;
        ai->ai_canonname = (char*)malloc(n);
        if (ai->ai_canonname) memcpy(ai->ai_canonname, canon, n);
    }
    return ai;
}

int getaddrinfo(const char* node, const char* service,
                const struct addrinfo* hints, struct addrinfo** res) {
    int flags = hints ? hints->ai_flags : 0;
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    if (!res) return EAI_FAIL;
    *res = 0;
    if (!node && !service) return EAI_NONAME;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if (socktype != 0 && socktype != SOCK_STREAM && socktype != SOCK_DGRAM) return EAI_SOCKTYPE;

    int port;
    int r = parse_port(service, socktype, (flags & AI_NUMERICSERV) != 0, &port);
    if (r != 0) return r;

    struct in_addr addr;
    if (!node) {
        addr.s_addr = (flags & AI_PASSIVE) ? htonl(INADDR_ANY) : htonl(INADDR_LOOPBACK);
    } else if (inet_aton(node, &addr)) {
        /* numeric */
    } else if (flags & AI_NUMERICHOST) {
        return EAI_NONAME;
    } else {
        int rr = resolve_name(node, &addr);
        if (rr == -ENOENT || rr == -EINVAL) return EAI_NONAME;
        if (rr == -ETIMEDOUT || rr == -EAGAIN) return EAI_AGAIN;
        if (rr < 0) return EAI_FAIL;
    }

    const char* canon = (flags & AI_CANONNAME) ? (node ? node : "localhost") : 0;
    struct addrinfo* head = 0;
    struct addrinfo** tail = &head;
    int types[2] = { SOCK_STREAM, SOCK_DGRAM };
    for (int i = 0; i < 2; i++) {
        if (socktype && socktype != types[i]) continue;
        struct addrinfo* ai = make_ai(addr, port, types[i], socktype ? protocol : 0,
                                      head ? 0 : canon);
        if (!ai) { freeaddrinfo(head); return EAI_MEMORY; }
        *tail = ai;
        tail = &ai->ai_next;
    }
    *res = head;
    return 0;
}

void freeaddrinfo(struct addrinfo* res) {
    while (res) {
        struct addrinfo* next = res->ai_next;
        free(res->ai_canonname);
        free(res);
        res = next;
    }
}

const char* gai_strerror(int errcode) {
    switch (errcode) {
        case 0: return "Success";
        case EAI_BADFLAGS: return "Invalid flags";
        case EAI_NONAME: return "Name or service not known";
        case EAI_AGAIN: return "Temporary failure in name resolution";
        case EAI_FAIL: return "Non-recoverable failure in name resolution";
        case EAI_FAMILY: return "Address family not supported";
        case EAI_SOCKTYPE: return "Socket type not supported";
        case EAI_SERVICE: return "Service not supported for socket type";
        case EAI_MEMORY: return "Memory allocation failure";
        case EAI_SYSTEM: return "System error";
        case EAI_OVERFLOW: return "Argument buffer overflow";
        default: return "Unknown error";
    }
}

int getnameinfo(const struct sockaddr* sa, socklen_t salen, char* host, socklen_t hostlen,
                char* serv, socklen_t servlen, int flags) {
    if (!sa || sa->sa_family != AF_INET || salen < sizeof(struct sockaddr_in)) return EAI_FAMILY;
    const struct sockaddr_in* sin = (const struct sockaddr_in*)sa;
    if (host && hostlen) {
        if (flags & NI_NAMEREQD) return EAI_NONAME; /* no reverse DNS */
        if (!inet_ntop(AF_INET, &sin->sin_addr, host, hostlen)) return EAI_OVERFLOW;
    }
    if (serv && servlen) {
        int port = ntohs(sin->sin_port);
        struct servent* se = (flags & NI_NUMERICSERV) ? 0 :
            getservbyport(sin->sin_port, (flags & NI_DGRAM) ? "udp" : "tcp");
        int n = se ? snprintf(serv, servlen, "%s", se->s_name) : snprintf(serv, servlen, "%d", port);
        if (n < 0 || (socklen_t)n >= servlen) return EAI_OVERFLOW;
    }
    return 0;
}

const char* hstrerror(int err) {
    switch (err) {
        case HOST_NOT_FOUND: return "Unknown host";
        case TRY_AGAIN: return "Host name lookup failure";
        case NO_RECOVERY: return "Unknown server error";
        case NO_DATA: return "No address associated with name";
        default: return "Resolver error";
    }
}

void herror(const char* s) {
    if (s && *s) fprintf(stderr, "%s: %s\n", s, hstrerror(h_errno));
    else fprintf(stderr, "%s\n", hstrerror(h_errno));
}
