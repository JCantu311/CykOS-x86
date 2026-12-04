/* Process groups, sessions and group membership. CykOS has neither process
 * groups nor sessions: every process is treated as the leader of its own
 * group and session, which matches the terminal's TIOCGPGRP answer (the pid
 * of the foreground command). Users have one group and no supplementary
 * groups. */
#include <unistd.h>

pid_t getpgrp(void) { return getpid(); }
pid_t getpgid(pid_t pid) { return pid == 0 ? getpid() : pid; }
pid_t setsid(void) { return getpid(); }
pid_t getsid(pid_t pid) { return pid == 0 ? getpid() : pid; }
int setpgid(pid_t pid, pid_t pgid) { (void)pid; (void)pgid; return 0; }

int group_member(gid_t gid) {
    return gid == getgid() || gid == getegid();
}
