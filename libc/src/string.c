#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>
#include <errno.h>

int strcasecmp(const char* left, const char* right) {
    while (*left && *right) {
        int a = tolower((unsigned char)*left++);
        int b = tolower((unsigned char)*right++);
        if (a != b) return a - b;
    }
    return (unsigned char)*left - (unsigned char)*right;
}

int strncasecmp(const char* left, const char* right, size_t count) {
    while (count && *left && *right) {
        int a = tolower((unsigned char)*left++);
        int b = tolower((unsigned char)*right++);
        if (a != b) return a - b;
        --count;
    }
    if (!count) return 0;
    return (unsigned char)*left - (unsigned char)*right;
}

size_t strlen(const char* s) {
    size_t len = 0;
    while (s && s[len]) len++;
    return len;
}

char* strcpy(char* dest, const char* src) {
    char* d = dest;
    while ((*d++ = *src++));
    return dest;
}

char* strncpy(char* dest, const char* src, size_t n) {
    size_t i;
    for (i = 0; i < n && src[i] != '\0'; i++)
        dest[i] = src[i];
    for ( ; i < n; i++)
        dest[i] = '\0';
    return dest;
}

char* strcat(char* dest, const char* src) {
    char* d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

char* strncat(char* dest, const char* src, size_t n) {
    char* d = dest;
    while (*d) d++;
    size_t i = 0;
    while (i < n && *src) {
        *d++ = *src++;
        i++;
    }
    *d = '\0';
    return dest;
}

int strcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) {
        s1++;
        s2++;
    }
    return (unsigned char)*s1 - (unsigned char)*s2;
}

int strcoll(const char* s1, const char* s2) {
    return strcmp(s1, s2);
}

char* strerror(int error_number) {
    switch (error_number) {
        case 0: return (char*)"Success";
        case EPERM: return (char*)"Operation not permitted";
        case ENOENT: return (char*)"No such file or directory";
        case EINTR: return (char*)"Interrupted system call";
        case EIO: return (char*)"Input/output error";
        case EBADF: return (char*)"Bad file descriptor";
        case EACCES: return (char*)"Permission denied";
        case EEXIST: return (char*)"File exists";
        case ENOTDIR: return (char*)"Not a directory";
        case EISDIR: return (char*)"Is a directory";
        case EINVAL: return (char*)"Invalid argument";
        case ENOSPC: return (char*)"No space left on device";
        case EROFS: return (char*)"Read-only file system";
        case ENOSYS: return (char*)"Function not implemented";
        case ENOMEM: return (char*)"Out of memory";
        case EAGAIN: return (char*)"Resource temporarily unavailable";
        case EPIPE: return (char*)"Broken pipe";
        case EFAULT: return (char*)"Bad address";
        case EMFILE: return (char*)"Too many open files";
        case ENOTSOCK: return (char*)"Socket operation on non-socket";
        case EDESTADDRREQ: return (char*)"Destination address required";
        case EMSGSIZE: return (char*)"Message too long";
        case EPROTOTYPE: return (char*)"Protocol wrong type for socket";
        case ENOPROTOOPT: return (char*)"Protocol not available";
        case EPROTONOSUPPORT: return (char*)"Protocol not supported";
        case EOPNOTSUPP: return (char*)"Operation not supported";
        case EAFNOSUPPORT: return (char*)"Address family not supported by protocol";
        case EADDRINUSE: return (char*)"Address already in use";
        case EADDRNOTAVAIL: return (char*)"Cannot assign requested address";
        case ENETDOWN: return (char*)"Network is down";
        case ENETUNREACH: return (char*)"Network is unreachable";
        case ECONNABORTED: return (char*)"Software caused connection abort";
        case ECONNRESET: return (char*)"Connection reset by peer";
        case ENOBUFS: return (char*)"No buffer space available";
        case EISCONN: return (char*)"Transport endpoint is already connected";
        case ENOTCONN: return (char*)"Transport endpoint is not connected";
        case ETIMEDOUT: return (char*)"Connection timed out";
        case ECONNREFUSED: return (char*)"Connection refused";
        case EHOSTUNREACH: return (char*)"No route to host";
        case EALREADY: return (char*)"Operation already in progress";
        case EINPROGRESS: return (char*)"Operation now in progress";
        case ENOTBLK: return (char*)"Block device required";
        case ENOMSG: return (char*)"No message of desired type";
        case EIDRM: return (char*)"Identifier removed";
        case ENOSTR: return (char*)"Device not a stream";
        case ENODATA: return (char*)"No data available";
        case ETIME: return (char*)"Timer expired";
        case ENOSR: return (char*)"Out of streams resources";
        case EREMOTE: return (char*)"Object is remote";
        case ENOLINK: return (char*)"Link has been severed";
        case ECOMM: return (char*)"Communication error on send";
        case EPROTO: return (char*)"Protocol error";
        case EMULTIHOP: return (char*)"Multihop attempted";
        case EBADMSG: return (char*)"Bad message";
        case EUSERS: return (char*)"Too many users";
        case ESOCKTNOSUPPORT: return (char*)"Socket type not supported";
        case EPFNOSUPPORT: return (char*)"Protocol family not supported";
        case ENETRESET: return (char*)"Network dropped connection on reset";
        case ESHUTDOWN: return (char*)"Cannot send after transport endpoint shutdown";
        case ETOOMANYREFS: return (char*)"Too many references";
        case ESTALE: return (char*)"Stale file handle";
        case EDQUOT: return (char*)"Disk quota exceeded";
        case ECANCELED: return (char*)"Operation canceled";
        case EOWNERDEAD: return (char*)"Owner died";
        case ENOTRECOVERABLE: return (char*)"State not recoverable";
        case ESRCH: return (char*)"No such process";
        case ENXIO: return (char*)"No such device or address";
        case E2BIG: return (char*)"Argument list too long";
        case ENOEXEC: return (char*)"Exec format error";
        case ECHILD: return (char*)"No child processes";
        case EBUSY: return (char*)"Device or resource busy";
        case EXDEV: return (char*)"Invalid cross-device link";
        case ENODEV: return (char*)"No such device";
        case ENFILE: return (char*)"Too many open files in system";
        case ENOTTY: return (char*)"Inappropriate ioctl for device";
        case ETXTBSY: return (char*)"Text file busy";
        case EFBIG: return (char*)"File too large";
        case ESPIPE: return (char*)"Illegal seek";
        case EMLINK: return (char*)"Too many links";
        case EDOM: return (char*)"Numerical argument out of domain";
        case ERANGE: return (char*)"Numerical result out of range";
        case EDEADLK: return (char*)"Resource deadlock avoided";
        case ENAMETOOLONG: return (char*)"File name too long";
        case ENOLCK: return (char*)"No locks available";
        case ENOTEMPTY: return (char*)"Directory not empty";
        case ELOOP: return (char*)"Too many levels of symbolic links";
        case EOVERFLOW: return (char*)"Value too large for defined data type";
        case EILSEQ: return (char*)"Invalid or incomplete multibyte or wide character";
        case EHOSTDOWN: return (char*)"Host is down";
        default: return (char*)"Unknown error";
    }
}

int strncmp(const char* s1, const char* s2, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s1[i] != s2[i])
            return (unsigned char)s1[i] - (unsigned char)s2[i];
        if (s1[i] == '\0')
            return 0;
    }
    return 0;
}

char* strchr(const char* s, int c) {
    char ch = (char)c;
    while (*s) {
        if (*s == ch) return (char*)s;
        s++;
    }
    return (ch == '\0') ? (char*)s : NULL;
}

char* strrchr(const char* s, int c) {
    char ch = (char)c;
    const char* last = NULL;
    while (*s) {
        if (*s == ch) last = s;
        s++;
    }
    if (ch == '\0') return (char*)s;
    return (char*)last;
}

char* strstr(const char* haystack, const char* needle) {
    if (!*needle) return (char*)haystack;
    for (; *haystack; haystack++) {
        if (*haystack == *needle) {
            const char* h = haystack;
            const char* n = needle;
            while (*h && *n && (*h == *n)) {
                h++;
                n++;
            }
            if (!*n) return (char*)haystack;
        }
    }
    return NULL;
}

char* strpbrk(const char* s, const char* accept) {
    for (; *s; s++) {
        if (strchr(accept, *s)) return (char*)s;
    }
    return NULL;
}

size_t strspn(const char* s, const char* accept) {
    size_t length = 0;
    while (s[length] && strchr(accept, s[length])) length++;
    return length;
}

char* strdup(const char* s) {
    size_t len = strlen(s);
    char* copy = (char*)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len + 1);
    return copy;
}

char* strndup(const char* s, size_t n) {
    size_t len = strlen(s);
    if (len > n) len = n;
    char* copy = (char*)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

size_t strcspn(const char* s, const char* reject) {
    size_t count = 0;
    for (; *s; s++) {
        if (strchr(reject, *s)) break;
        count++;
    }
    return count;
}

char* strtok_r(char* str, const char* delim, char** saveptr) {
    if (str != NULL) *saveptr = str;
    if (*saveptr == NULL) return NULL;

    char* pos = *saveptr;
    while (*pos && strchr(delim, *pos)) pos++;
    if (*pos == '\0') { *saveptr = NULL; return NULL; }

    char* start = pos;
    while (*pos && !strchr(delim, *pos)) pos++;
    if (*pos) { *pos = '\0'; *saveptr = pos + 1; }
    else { *saveptr = NULL; }
    return start;
}

static char* strtok_pos = NULL;

char* strtok(char* str, const char* delim) {
    if (str != NULL) {
        strtok_pos = str;
    }
    if (strtok_pos == NULL) return NULL;

    while (*strtok_pos && strchr(delim, *strtok_pos)) {
        strtok_pos++;
    }
    if (*strtok_pos == '\0') {
        strtok_pos = NULL;
        return NULL;
    }

    char* start = strtok_pos;
    while (*strtok_pos && !strchr(delim, *strtok_pos)) {
        strtok_pos++;
    }

    if (*strtok_pos) {
        *strtok_pos = '\0';
        strtok_pos++;
    } else {
        strtok_pos = NULL;
    }

    return start;
}

/* String instructions move four bytes per step; the i386 ABI guarantees the
 * direction flag is clear on function entry. */
typedef unsigned int __attribute__((may_alias)) word_alias_t;

void* memset(void* s, int c, size_t n) {
    void* d = s;
    unsigned int fill = (unsigned char)c * 0x01010101u;
    size_t words = n >> 2, tail = n & 3u;
    __asm__ volatile("rep stosl" : "+D"(d), "+c"(words) : "a"(fill) : "memory");
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(tail) : "a"(fill) : "memory");
    return s;
}

void* memcpy(void* dest, const void* src, size_t n) {
    void* d = dest;
    size_t words = n >> 2, tail = n & 3u;
    __asm__ volatile("rep movsl" : "+D"(d), "+S"(src), "+c"(words) : : "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(src), "+c"(tail) : : "memory");
    return dest;
}

void* memmove(void* dest, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dest;
    const unsigned char* s = (const unsigned char*)src;
    /* A forward copy is safe unless the destination starts inside the source. */
    if (d <= s || d >= s + n) return memcpy(dest, src, n);
    /* Backwards, a word at a time once aligned; each word is loaded before it
     * is stored, so overlaps of any distance are handled. */
    d += n;
    s += n;
    while (n && ((unsigned int)d & 3u)) { *--d = *--s; n--; }
    while (n >= 4u) {
        d -= 4; s -= 4; n -= 4u;
        *(word_alias_t*)d = *(const word_alias_t*)s;
    }
    while (n--) *--d = *--s;
    return dest;
}

int memcmp(const void* s1, const void* s2, size_t n) {
    const unsigned char* p1 = (const unsigned char*)s1;
    const unsigned char* p2 = (const unsigned char*)s2;
    for (size_t i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

/* bcmp (strings.h): zero when the buffers are equal. */
int bcmp(const void* s1, const void* s2, size_t n) {
    return memcmp(s1, s2, n) != 0;
}

void bzero(void* s, size_t n) {
    memset(s, 0, n);
}

void bcopy(const void* src, void* dest, size_t n) { memmove(dest, src, n); }
char* index(const char* s, int c) { return strchr(s, c); }
char* rindex(const char* s, int c) { return strrchr(s, c); }

int ffs(int i) { return __builtin_ffs(i); }
int ffsl(long i) { return __builtin_ffsl(i); }
int ffsll(long long i) {
    /* Two 32-bit halves: __builtin_ffsll would be fine too, but keep libc
     * free of anything that might need libgcc. */
    unsigned int lo = (unsigned int)i, hi = (unsigned int)((unsigned long long)i >> 32);
    return lo ? __builtin_ffs((int)lo) : hi ? 32 + __builtin_ffs((int)hi) : 0;
}

int strcasecmp_l(const char* a, const char* b, struct __cykos_locale* loc) {
    (void)loc;
    return strcasecmp(a, b);
}
int strncasecmp_l(const char* a, const char* b, size_t n, struct __cykos_locale* loc) {
    (void)loc;
    return strncasecmp(a, b, n);
}

void* memchr(const void* s, int c, size_t n) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char ch = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == ch) return (void*)(p + i);
    }
    return NULL;
}
