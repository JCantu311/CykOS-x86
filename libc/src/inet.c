/* IPv4 address conversion and byte-order functions. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <errno.h>
#include <string.h>

#undef htons
#undef ntohs
#undef htonl
#undef ntohl
const struct in6_addr in6addr_any = IN6ADDR_ANY_INIT;
const struct in6_addr in6addr_loopback = IN6ADDR_LOOPBACK_INIT;
uint16_t htons(uint16_t v) { return __cykos_bswap16(v); }
uint16_t ntohs(uint16_t v) { return __cykos_bswap16(v); }
uint32_t htonl(uint32_t v) { return __cykos_bswap32(v); }
uint32_t ntohl(uint32_t v) { return __cykos_bswap32(v); }

/* Classic inet_aton: accepts a, a.b, a.b.c and a.b.c.d with decimal, octal
 * (leading 0) or hex (0x) parts. */
int inet_aton(const char* cp, struct in_addr* inp) {
    unsigned long parts[4];
    int n = 0;
    const char* s = cp;
    if (!s || !*s) return 0;
    for (;;) {
        unsigned long v = 0;
        int base = 10, digits = 0;
        if (*s == '0') {
            base = 8;
            s++;
            digits = 1;
            if (*s == 'x' || *s == 'X') { base = 16; s++; digits = 0; }
        }
        for (;; s++) {
            int d;
            if (*s >= '0' && *s <= '9') d = *s - '0';
            else if (base == 16 && *s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
            else if (base == 16 && *s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
            else break;
            if (d >= base) return 0;
            v = v * (unsigned long)base + (unsigned long)d;
            if (v > 0xFFFFFFFFul) return 0;
            digits++;
        }
        if (!digits) return 0;
        if (n >= 4) return 0;
        parts[n++] = v;
        if (*s == '.') { s++; continue; }
        if (*s != '\0') return 0;
        break;
    }
    unsigned long addr;
    switch (n) {
        case 1: addr = parts[0]; break;
        case 2: if (parts[0] > 255 || parts[1] > 0xFFFFFF) return 0;
                addr = (parts[0] << 24) | parts[1]; break;
        case 3: if (parts[0] > 255 || parts[1] > 255 || parts[2] > 0xFFFF) return 0;
                addr = (parts[0] << 24) | (parts[1] << 16) | parts[2]; break;
        default: if (parts[0] > 255 || parts[1] > 255 || parts[2] > 255 || parts[3] > 255) return 0;
                addr = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]; break;
    }
    if (inp) inp->s_addr = __cykos_bswap32((uint32_t)addr);
    return 1;
}

in_addr_t inet_addr(const char* cp) {
    struct in_addr a;
    if (!inet_aton(cp, &a)) return INADDR_NONE;
    return a.s_addr;
}

const char* inet_ntop(int af, const void* src, char* dst, socklen_t size) {
    if (af != AF_INET) { errno = EAFNOSUPPORT; return 0; }
    const unsigned char* b = (const unsigned char*)src;
    char tmp[INET_ADDRSTRLEN];
    int pos = 0;
    for (int i = 0; i < 4; i++) {
        unsigned int v = b[i];
        if (v >= 100) tmp[pos++] = (char)('0' + v / 100);
        if (v >= 10) tmp[pos++] = (char)('0' + (v / 10) % 10);
        tmp[pos++] = (char)('0' + v % 10);
        if (i < 3) tmp[pos++] = '.';
    }
    tmp[pos] = '\0';
    if ((socklen_t)pos + 1 > size) { errno = ENOSPC; return 0; }
    memcpy(dst, tmp, (size_t)pos + 1);
    return dst;
}

char* inet_ntoa(struct in_addr in) {
    static char buf[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &in, buf, sizeof(buf));
    return buf;
}

/* inet_pton accepts only the strict dotted-decimal form. */
int inet_pton(int af, const char* src, void* dst) {
    if (af != AF_INET) { errno = EAFNOSUPPORT; return -1; }
    unsigned char out[4];
    for (int i = 0; i < 4; i++) {
        unsigned int v = 0;
        int digits = 0;
        while (*src >= '0' && *src <= '9') {
            if (digits == 1 && v == 0) return 0; /* no leading zeros */
            v = v * 10u + (unsigned int)(*src++ - '0');
            if (++digits > 3 || v > 255u) return 0;
        }
        if (!digits) return 0;
        out[i] = (unsigned char)v;
        if (i < 3 && *src++ != '.') return 0;
    }
    if (*src) return 0;
    memcpy(dst, out, 4);
    return 1;
}
