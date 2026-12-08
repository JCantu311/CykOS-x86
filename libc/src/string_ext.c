/* String functions from POSIX, BSD and GNU. */
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>

size_t strnlen(const char* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}

char* stpcpy(char* dest, const char* src) {
    while ((*dest = *src++)) dest++;
    return dest;
}

char* stpncpy(char* dest, const char* src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dest[i] = src[i];
    char* end = dest + i;
    for (; i < n; i++) dest[i] = '\0';
    return end;
}

void* mempcpy(void* dest, const void* src, size_t n) {
    return (char*)memcpy(dest, src, n) + n;
}

size_t strlcpy(char* dest, const char* src, size_t size) {
    size_t len = strlen(src);
    if (size) {
        size_t n = len < size - 1 ? len : size - 1;
        memcpy(dest, src, n);
        dest[n] = '\0';
    }
    return len;
}

size_t strlcat(char* dest, const char* src, size_t size) {
    size_t used = strnlen(dest, size);
    if (used == size) return size + strlen(src);
    return used + strlcpy(dest + used, src, size - used);
}

char* strsep(char** stringp, const char* delim) {
    char* s = *stringp;
    if (!s) return NULL;
    char* end = s + strcspn(s, delim);
    if (*end) { *end = '\0'; *stringp = end + 1; }
    else *stringp = NULL;
    return s;
}

char* strcasestr(const char* haystack, const char* needle) {
    size_t n = strlen(needle);
    for (; *haystack; haystack++)
        if (strncasecmp(haystack, needle, n) == 0) return (char*)haystack;
    return n == 0 ? (char*)haystack : NULL;
}

void* memmem(const void* haystack, size_t hlen, const void* needle, size_t nlen) {
    const unsigned char* h = haystack;
    if (nlen == 0) return (void*)h;
    while (hlen >= nlen) {
        const unsigned char* p = memchr(h, *(const unsigned char*)needle, hlen - nlen + 1);
        if (!p) return NULL;
        if (memcmp(p, needle, nlen) == 0) return (void*)p;
        hlen -= (size_t)(p - h) + 1;
        h = p + 1;
    }
    return NULL;
}

/* "C" collation: strxfrm copies, so strcmp of results matches strcoll. */
size_t strxfrm(char* dest, const char* src, size_t n) {
    size_t len = strlen(src);
    if (len < n) memcpy(dest, src, len + 1);
    return len;
}

/* XSI strerror_r: the message is copied into buf. */
int strerror_r(int errnum, char* buf, size_t buflen) {
    const char* msg = strerror(errnum);
    size_t len = strlen(msg);
    if (buflen == 0) return ERANGE;
    if (len >= buflen) {
        memcpy(buf, msg, buflen - 1);
        buf[buflen - 1] = '\0';
        return ERANGE;
    }
    memcpy(buf, msg, len + 1);
    return 0;
}

static const char* const g_signal_names[_NSIG] = {
    [SIGHUP] = "Hangup", [SIGINT] = "Interrupt", [SIGQUIT] = "Quit",
    [SIGILL] = "Illegal instruction", [SIGTRAP] = "Trace/breakpoint trap",
    [SIGABRT] = "Aborted", [SIGBUS] = "Bus error",
    [SIGFPE] = "Floating point exception", [SIGKILL] = "Killed",
    [SIGUSR1] = "User defined signal 1", [SIGSEGV] = "Segmentation fault",
    [SIGUSR2] = "User defined signal 2", [SIGPIPE] = "Broken pipe",
    [SIGALRM] = "Alarm clock", [SIGTERM] = "Terminated",
    [SIGCHLD] = "Child exited", [SIGCONT] = "Continued",
    [SIGSTOP] = "Stopped (signal)", [SIGTSTP] = "Stopped",
    [SIGTTIN] = "Stopped (tty input)", [SIGTTOU] = "Stopped (tty output)",
    [SIGXCPU] = "CPU time limit exceeded", [SIGXFSZ] = "File size limit exceeded",
    [SIGVTALRM] = "Virtual timer expired", [SIGPROF] = "Profiling timer expired",
    [SIGWINCH] = "Window changed", [SIGSYS] = "Bad system call",
};

char* strsignal(int sig) {
    static char unknown[32];
    if (sig > 0 && sig < _NSIG && g_signal_names[sig]) return (char*)g_signal_names[sig];
    snprintf(unknown, sizeof(unknown), "Unknown signal %d", sig);
    return unknown;
}

void explicit_bzero(void* s, size_t n) {
    memset(s, 0, n);
    __asm__ __volatile__("" : : "r"(s) : "memory");
}
