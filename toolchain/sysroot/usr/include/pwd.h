#ifndef _PWD_H
#define _PWD_H

/* User database. Accounts are kept by the kernel and not readable by
 * programs, so getpwuid()/getpwnam() describe only the logged-in user, from
 * the USER and HOME environment variables the shell sets; other users are
 * reported as not found. */

#include <sys/types.h>

struct passwd {
    char* pw_name;
    char* pw_passwd;
    uid_t pw_uid;
    gid_t pw_gid;
    char* pw_gecos;
    char* pw_dir;
    char* pw_shell;
};

struct passwd* getpwuid(uid_t uid);
struct passwd* getpwnam(const char* name);

#endif /* _PWD_H */
