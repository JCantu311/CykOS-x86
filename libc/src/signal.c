#include <signal.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include "syscall.h"

#define SIGNAL_STRINGIFY_INNER(value) #value
#define SIGNAL_STRINGIFY(value) SIGNAL_STRINGIFY_INNER(value)

/* Counts the handlers that have returned through __cykos_sigreturn, which
 * libc installs as the restorer of every handler; pause() uses it. */
static volatile unsigned int g_signal_handlers_run;

static void __attribute__((used, noinline)) cykos_signal_handled(void) {
    g_signal_handlers_run++;
}

/* A handler returns here. The call returns with %esp where it was, at the
 * signal frame that SYS_SIGRETURN restores. */
static void __attribute__((naked, noreturn, used)) __cykos_sigreturn(void) {
    __asm__ volatile("call cykos_signal_handled\n\t"
                     "movl $" SIGNAL_STRINGIFY(SYS_SIGRETURN) ", %eax\n\tint $0x80\n\tud2");
}

static int signal_syscall_result(int result) {
    if (__syscall_is_error(result))
        return __syscall_fail(result, EINVAL);
    return result;
}

sighandler_t signal(int signum, sighandler_t handler) {
    struct sigaction action;
    struct sigaction old_action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    action.sa_flags = SA_RESTART;
    action.sa_restorer = __cykos_sigreturn;
    if (sigaction(signum, &action, &old_action) < 0)
        return SIG_ERR;
    return old_action.sa_handler;
}

int sigaction(int signum, const struct sigaction* action,
              struct sigaction* old_action) {
    if (signum < 1 || signum >= NSIG || signum == SIGKILL || signum == SIGSTOP) {
        errno = EINVAL;
        return -1;
    }

    struct sigaction local_action;
    if (action) {
        local_action = *action;
        /* sa_restorer is not a POSIX field, so programs leave it
         * uninitialized: as on Linux, it is used only with SA_RESTORER. */
        if (!(local_action.sa_flags & SA_RESTORER))
            local_action.sa_restorer = (void (*)(void))0;
        if (local_action.sa_handler != SIG_DFL &&
            local_action.sa_handler != SIG_IGN && !local_action.sa_restorer) {
            local_action.sa_restorer = __cykos_sigreturn;
            local_action.sa_flags |= SA_RESTORER;
        }
        action = &local_action;
    }

    return signal_syscall_result(__syscall3(
        SYS_SIGACTION, signum, (int)action, (int)old_action));
}

int raise(int sig) {
    if (sig < 1 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    return signal_syscall_result(__syscall2(SYS_TKILL,
        __syscall0(SYS_GETTID), sig));
}

int sigemptyset(sigset_t* set) {
    if (!set) {
        errno = EINVAL;
        return -1;
    }
    *set = 0;
    return 0;
}

int sigfillset(sigset_t* set) {
    if (!set) {
        errno = EINVAL;
        return -1;
    }
    *set = ~(sigset_t)0;
    return 0;
}

int sigaddset(sigset_t* set, int signum) {
    if (!set || signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set |= 1u << signum;
    return 0;
}

int sigdelset(sigset_t* set, int signum) {
    if (!set || signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    *set &= ~(1u << signum);
    return 0;
}

int sigismember(const sigset_t* set, int signum) {
    if (!set || signum < 1 || signum >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    return (*set & (1u << signum)) ? 1 : 0;
}

int sigprocmask(int how, const sigset_t* set, sigset_t* oldset) {
    return signal_syscall_result(__syscall3(
        SYS_SIGPROCMASK, how, (int)set, (int)oldset));
}

int kill(pid_t pid, int sig) {
    if (sig < 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    return signal_syscall_result(__syscall2(SYS_KILL, (int)pid, sig));
}

int sigaltstack(const stack_t* ss, stack_t* old) {
    static stack_t g_stack = { NULL, SS_DISABLE, 0 };
    if (old) *old = g_stack;
    if (ss) {
        if (!(ss->ss_flags & SS_DISABLE) && ss->ss_size < MINSIGSTKSZ) {
            errno = ENOMEM;
            return -1;
        }
        g_stack = *ss;
    }
    return 0;
}

int sigpending(sigset_t* set) {
    return signal_syscall_result(__syscall1(SYS_SIGPENDING, (int)set));
}

int sigsuspend(const sigset_t* mask) {
    return signal_syscall_result(__syscall1(SYS_SIGSUSPEND, (int)mask));
}

int pthread_sigmask(int how, const sigset_t* set, sigset_t* oldset) {
    int result = sigprocmask(how, set, oldset);
    return result == 0 ? 0 : errno;
}

/* Waits until a signal handler has run. Signals whose default action is to
 * ignore them (SIGCHLD and others) wake sigsuspend but not pause. */
int pause(void) {
    sigset_t mask;
    unsigned int seen = g_signal_handlers_run;
    if (sigprocmask(SIG_BLOCK, NULL, &mask) != 0) return -1;
    while (g_signal_handlers_run == seen) sigsuspend(&mask);
    errno = EINTR;
    return -1;
}
