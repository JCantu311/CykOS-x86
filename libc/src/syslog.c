#include <syslog.h>
#include <stdio.h>
#include <unistd.h>

static const char* g_ident;
static int g_option;
static int g_mask = 0xFF;

void openlog(const char* ident, int option, int facility) {
    (void)facility;
    g_ident = ident;
    g_option = option;
}

void closelog(void) {
    g_ident = NULL;
    g_option = 0;
}

int setlogmask(int mask) {
    int old = g_mask;
    if (mask) g_mask = mask;
    return old;
}

void vsyslog(int priority, const char* format, va_list ap) {
    if (!(g_mask & LOG_MASK(LOG_PRI(priority))) || !(g_option & LOG_PERROR)) return;
    if (g_ident) fprintf(stderr, "%s", g_ident);
    if (g_option & LOG_PID) fprintf(stderr, "[%d]", (int)getpid());
    if (g_ident || (g_option & LOG_PID)) fputs(": ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
}

void syslog(int priority, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    vsyslog(priority, format, ap);
    va_end(ap);
}
