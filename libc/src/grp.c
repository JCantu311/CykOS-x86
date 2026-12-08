#include <grp.h>
#include <pwd.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

static struct group g_group;
static char* g_members[2];
static int g_enumerated;

static struct group* own_group(void) {
    gid_t gid = getgid();
    struct passwd* me = getpwuid(getuid());
    const char* name = gid == 0 ? "root" : me ? me->pw_name : "users";
    g_members[0] = me ? me->pw_name : NULL;
    g_members[1] = NULL;
    g_group.gr_name = (char*)name;
    g_group.gr_passwd = (char*)"x";
    g_group.gr_gid = gid;
    g_group.gr_mem = g_members;
    return &g_group;
}

struct group* getgrgid(gid_t gid) {
    if (gid == getgid()) return own_group();
    errno = ENOENT;
    return NULL;
}

struct group* getgrnam(const char* name) {
    struct group* g = own_group();
    if (name && strcmp(name, g->gr_name) == 0) return g;
    errno = ENOENT;
    return NULL;
}

struct group* getgrent(void) {
    if (g_enumerated) return NULL;
    g_enumerated = 1;
    return own_group();
}

void setgrent(void) { g_enumerated = 0; }
void endgrent(void) { g_enumerated = 0; }

int getgroups(int size, gid_t list[]) {
    if (size == 0) return 1;
    if (size < 0) { errno = EINVAL; return -1; }
    list[0] = getgid();
    return 1;
}

/* There are no supplementary groups. */
int initgroups(const char* user, gid_t group) {
    (void)user; (void)group;
    return 0;
}

int setgroups(size_t size, const gid_t* list) {
    (void)list;
    if (size > 1) { errno = EPERM; return -1; }
    return 0;
}
