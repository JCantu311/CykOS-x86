#ifndef _SIGNAL_H
#define _SIGNAL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/types.h>

/* C requires sig_atomic_t for values safely accessed from a signal handler. */
typedef int sig_atomic_t;

#define SIGHUP     1
#define SIGINT     2
#define SIGQUIT    3
#define SIGILL     4
#define SIGTRAP    5
#define SIGABRT    6
#define SIGBUS     7
#define SIGFPE     8
#define SIGKILL    9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGSYS    31
#define _NSIG     32
#define NSIG      _NSIG

typedef void (*sighandler_t)(int);
typedef unsigned int sigset_t;

#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

#define SA_NOCLDSTOP  1
#define SA_NOCLDWAIT  2
#define SA_SIGINFO    4
#define SA_RESTORER   0x04000000 /* sa_restorer is set (as on Linux) */
#define SA_RESTART    0x10000000
#define SA_NODEFER    0x40000000
#define SA_RESETHAND  0x80000000u

#define SIG_BLOCK     0
#define SIG_UNBLOCK   1
#define SIG_SETMASK   2

union sigval {
    int   sival_int;
    void* sival_ptr;
};

typedef struct {
    int          si_signo;
    int          si_errno;
    int          si_code;
    pid_t        si_pid;
    uid_t        si_uid;
    void*        si_addr;
    int          si_status;
    union sigval si_value;
} siginfo_t;

#define SI_USER    0
#define SI_QUEUE   (-1)
#define SI_TKILL   (-6)

/* sa_handler and sa_sigaction (SA_SIGINFO) share their storage. */
struct sigaction {
    union {
        sighandler_t __sa_handler;
        void (*__sa_sigaction)(int, siginfo_t*, void*);
    } __sa_u;
    sigset_t     sa_mask;
    int          sa_flags;
    void       (*sa_restorer)(void);
};
#define sa_handler   __sa_u.__sa_handler
#define sa_sigaction __sa_u.__sa_sigaction

sighandler_t signal(int signum, sighandler_t handler);
int  sigaction(int signum, const struct sigaction* act,
               struct sigaction* oldact);
int  raise(int sig);
int  kill(pid_t pid, int sig);

int  sigemptyset(sigset_t* set);
int  sigfillset(sigset_t* set);
int  sigaddset(sigset_t* set, int signum);
int  sigdelset(sigset_t* set, int signum);
int  sigismember(const sigset_t* set, int signum);
int  sigprocmask(int how, const sigset_t* set, sigset_t* oldset);
/* Signal masks are per thread; dispositions are shared by the process. */
int  pthread_sigmask(int how, const sigset_t* set, sigset_t* oldset);

/* Alternate signal stack configuration. Signal delivery currently uses the
 * regular user stack. */
#define SS_ONSTACK  1
#define SS_DISABLE  2
#define MINSIGSTKSZ 2048
#define SIGSTKSZ    8192
typedef struct {
    void*  ss_sp;
    int    ss_flags;
    size_t ss_size;
} stack_t;
int sigaltstack(const stack_t* ss, stack_t* old);
int sigsuspend(const sigset_t* mask);
int sigpending(sigset_t* set);

#ifdef __cplusplus
}
#endif

#endif
