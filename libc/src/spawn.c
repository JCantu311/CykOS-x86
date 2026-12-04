#include <spawn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { ACT_OPEN, ACT_CLOSE, ACT_DUP2 };

struct __spawn_action {
    int kind;
    int fd;
    int newfd;          /* dup2 target */
    int oflag;
    mode_t mode;
    char* path;         /* open */
};

int posix_spawn_file_actions_init(posix_spawn_file_actions_t* fa) {
    fa->count = 0;
    fa->capacity = 0;
    fa->actions = NULL;
    return 0;
}

int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t* fa) {
    for (int i = 0; i < fa->count; i++) free(fa->actions[i].path);
    free(fa->actions);
    return posix_spawn_file_actions_init(fa);
}

static struct __spawn_action* add_action(posix_spawn_file_actions_t* fa) {
    if (fa->count == fa->capacity) {
        int capacity = fa->capacity ? fa->capacity * 2 : 4;
        struct __spawn_action* grown = realloc(fa->actions, (size_t)capacity * sizeof(*grown));
        if (!grown) return NULL;
        fa->actions = grown;
        fa->capacity = capacity;
    }
    struct __spawn_action* a = &fa->actions[fa->count++];
    memset(a, 0, sizeof(*a));
    return a;
}

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t* fa, int fd, const char* path,
                                     int oflag, mode_t mode) {
    if (fd < 0) return EBADF;
    char* copy = strdup(path);
    if (!copy) return ENOMEM;
    struct __spawn_action* a = add_action(fa);
    if (!a) { free(copy); return ENOMEM; }
    a->kind = ACT_OPEN; a->fd = fd; a->path = copy; a->oflag = oflag; a->mode = mode;
    return 0;
}

int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t* fa, int fd) {
    if (fd < 0) return EBADF;
    struct __spawn_action* a = add_action(fa);
    if (!a) return ENOMEM;
    a->kind = ACT_CLOSE; a->fd = fd;
    return 0;
}

int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t* fa, int fd, int newfd) {
    if (fd < 0 || newfd < 0) return EBADF;
    struct __spawn_action* a = add_action(fa);
    if (!a) return ENOMEM;
    a->kind = ACT_DUP2; a->fd = fd; a->newfd = newfd;
    return 0;
}

int posix_spawnattr_init(posix_spawnattr_t* attr) {
    memset(attr, 0, sizeof(*attr));
    return 0;
}

int posix_spawnattr_destroy(posix_spawnattr_t* attr) { (void)attr; return 0; }
int posix_spawnattr_getflags(const posix_spawnattr_t* attr, short* flags) { *flags = attr->flags; return 0; }
int posix_spawnattr_setflags(posix_spawnattr_t* attr, short flags) { attr->flags = flags; return 0; }
int posix_spawnattr_getpgroup(const posix_spawnattr_t* attr, pid_t* pgroup) { *pgroup = attr->pgroup; return 0; }
int posix_spawnattr_setpgroup(posix_spawnattr_t* attr, pid_t pgroup) { attr->pgroup = pgroup; return 0; }
int posix_spawnattr_getsigmask(const posix_spawnattr_t* attr, sigset_t* mask) { *mask = attr->sigmask; return 0; }
int posix_spawnattr_setsigmask(posix_spawnattr_t* attr, const sigset_t* mask) { attr->sigmask = *mask; return 0; }
int posix_spawnattr_getsigdefault(const posix_spawnattr_t* attr, sigset_t* mask) { *mask = attr->sigdefault; return 0; }
int posix_spawnattr_setsigdefault(posix_spawnattr_t* attr, const sigset_t* mask) { attr->sigdefault = *mask; return 0; }

/* Runs in the child: applies the attributes and file actions, then execs.
 * Never returns. */
static void spawn_child(const char* path, int search, const posix_spawn_file_actions_t* fa,
                        const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    if (attr) {
        if (attr->flags & POSIX_SPAWN_SETSIGDEF) {
            for (int sig = 1; sig < 32; sig++)
                if (attr->sigdefault & (1u << sig)) signal(sig, SIG_DFL);
        }
        if (attr->flags & POSIX_SPAWN_SETSIGMASK) sigprocmask(SIG_SETMASK, &attr->sigmask, NULL);
        /* POSIX_SPAWN_SETPGROUP / RESETIDS / scheduling: CykOS has no process
         * groups, user IDs to reset or scheduler policies, so these are no-ops. */
    }
    if (fa) {
        for (int i = 0; i < fa->count; i++) {
            const struct __spawn_action* a = &fa->actions[i];
            if (a->kind == ACT_CLOSE) {
                close(a->fd);
            } else if (a->kind == ACT_DUP2) {
                if (dup2(a->fd, a->newfd) < 0) _exit(127);
            } else {
                int fd = open(a->path, a->oflag, a->mode);
                if (fd < 0) _exit(127);
                if (fd != a->fd) {
                    if (dup2(fd, a->fd) < 0) _exit(127);
                    close(fd);
                }
            }
        }
    }
    if (envp) environ = (char**)envp;   /* this is the child's own copy */
    if (search) execvp(path, argv);
    else execve(path, argv, environ);
    _exit(127);
}

static int do_spawn(pid_t* pid, const char* path, int search, const posix_spawn_file_actions_t* fa,
                    const posix_spawnattr_t* attr, char* const argv[], char* const envp[]) {
    int saved = errno;
    pid_t child = fork();
    if (child < 0) {
        int err = errno;
        errno = saved;
        return err;
    }
    if (child == 0) spawn_child(path, search, fa, attr, argv, envp);
    if (pid) *pid = child;
    return 0;
}

int posix_spawn(pid_t* pid, const char* path, const posix_spawn_file_actions_t* file_actions,
                const posix_spawnattr_t* attrp, char* const argv[], char* const envp[]) {
    return do_spawn(pid, path, 0, file_actions, attrp, argv, envp);
}

int posix_spawnp(pid_t* pid, const char* file, const posix_spawn_file_actions_t* file_actions,
                 const posix_spawnattr_t* attrp, char* const argv[], char* const envp[]) {
    return do_spawn(pid, file, 1, file_actions, attrp, argv, envp);
}
