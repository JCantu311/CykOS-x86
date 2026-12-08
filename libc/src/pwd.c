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

static int copy_passwd(const struct passwd* src, struct passwd* pwd,
                       char* buf, size_t buflen, struct passwd** result) {
    size_t n_name = strlen(src->pw_name) + 1;
    size_t n_pass = strlen(src->pw_passwd) + 1;
    size_t n_gecos = strlen(src->pw_gecos) + 1;
    size_t n_dir = strlen(src->pw_dir) + 1;
    size_t n_shell = strlen(src->pw_shell) + 1;
    if (n_name + n_pass + n_gecos + n_dir + n_shell > buflen) {
        *result = NULL;
        return ERANGE;
    }
    char* p = buf;
    pwd->pw_name = p;   memcpy(p, src->pw_name, n_name);     p += n_name;
    pwd->pw_passwd = p; memcpy(p, src->pw_passwd, n_pass);   p += n_pass;
    pwd->pw_uid = src->pw_uid;
    pwd->pw_gid = src->pw_gid;
    pwd->pw_gecos = p;  memcpy(p, src->pw_gecos, n_gecos);   p += n_gecos;
    pwd->pw_dir = p;    memcpy(p, src->pw_dir, n_dir);       p += n_dir;
    pwd->pw_shell = p;  memcpy(p, src->pw_shell, n_shell);
    *result = pwd;
    return 0;
}

int getpwuid_r(uid_t uid, struct passwd* pwd, char* buf, size_t buflen, struct passwd** result) {
    if (!pwd || !buf || !result) return EINVAL;
    if (uid != getuid()) {
        *result = NULL;
        return 0;
    }
    return copy_passwd(current_user(), pwd, buf, buflen, result);
}

int getpwnam_r(const char* name, struct passwd* pwd, char* buf, size_t buflen, struct passwd** result) {
    if (!pwd || !buf || !result) return EINVAL;
    struct passwd* me = current_user();
    if (!name || strcmp(name, me->pw_name) != 0) {
        *result = NULL;
        return 0;
    }
    return copy_passwd(me, pwd, buf, buflen, result);
}
