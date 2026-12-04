#include <pwd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct passwd g_entry;

static struct passwd* current_user(void) {
    const char* name = getenv("USER");
    const char* home = getenv("HOME");
    if (!name || !*name) name = getuid() == 0 ? "root" : "user";
    if (!home || !*home) home = "/";
    g_entry.pw_name = (char*)name;
    g_entry.pw_passwd = (char*)"x";
    g_entry.pw_uid = getuid();
    g_entry.pw_gid = getgid();
    g_entry.pw_gecos = (char*)name;
    g_entry.pw_dir = (char*)home;
    g_entry.pw_shell = (char*)"/BIN/SHELL.BIN";
    return &g_entry;
}

struct passwd* getpwuid(uid_t uid) {
    if (uid == getuid()) return current_user();
    errno = ENOENT;
    return NULL;
}

struct passwd* getpwnam(const char* name) {
    struct passwd* me = current_user();
    if (name && strcmp(name, me->pw_name) == 0) return me;
    errno = ENOENT;
    return NULL;
}

/* The login name: that of the logged-in user, as getpwuid() reports it. */
char* getlogin(void) {
    struct passwd* me = getpwuid(getuid());
    return me ? me->pw_name : NULL;
}
