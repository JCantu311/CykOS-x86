#ifndef _GRP_H
#define _GRP_H

#ifdef __cplusplus
extern "C" {
#endif

/* Group database. Like <pwd.h>, it describes only the logged-in user:
 * their primary group, named after the user (or "root" for gid 0). */
#include <sys/types.h>

struct group {
    char*  gr_name;
    char*  gr_passwd;
    gid_t  gr_gid;
    char** gr_mem;
};

struct group* getgrgid(gid_t gid);
struct group* getgrnam(const char* name);
struct group* getgrent(void);
void setgrent(void);
void endgrent(void);
int  getgroups(int size, gid_t list[]);
int  initgroups(const char* user, gid_t group);
int  setgroups(size_t size, const gid_t* list);

#ifdef __cplusplus
}
#endif

#endif
