/* Process and time system calls: exit, threads and futexes, fork, execve
 * and waiting, process and user ids, sleeping and yielding, clocks and
 * random numbers. */

#include "syscall.h"
#include "cykastd.h"
#include "heap.h"
#include "modload.h"
#include "usercmd.h"
#include "permissions.h"
#include "paging.h"
#include "sched.h"
#include "terminal.h"
#include "rtc.h"
#include "random.h"
#include "input.h"
#include "vfs.h"
#include "power.h"
#include <stddef.h>

#include "syscall_internal.h"


void syscall_process_call(registers_t* regs, unsigned int num,
                          unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    (void)arg1, (void)arg2, (void)arg3;
    switch (num) {
        case SYS_EXIT: {
            // arg1 = exit code
            regs->eax = arg1;
            if (sched_current_is_thread()) syscall_exit_current_task((int)(arg1 & 0xFFu) | 0x100);
            if (sched_current_pid() > 1u) syscall_exit_current_task((int)arg1);
            if (usercmd_is_running()) {
                usercmd_terminate((int)arg1);
            }
            break;
        }

        case SYS_THREAD_CREATE: {
            /* The thread enters user mode at arg1 with stack arg2 and TLS
             * (the %gs base) arg3; everything else is this caller's state. */
            registers_t thread_regs = *regs;
            thread_regs.eip = arg1;
            thread_regs.useresp = arg2;
            thread_regs.eax = 0;
            unsigned int pid = usercmd_current_pid();
            int tid = (regs->cs & 3u) && pid > 1u && sched_get_current_vm_space()
                ? sched_spawn_user_thread(&thread_regs, pid, arg3) : -1;
            regs->eax = (unsigned int)(tid > 0 ? tid : -EAGAIN);
            break;
        }

        case SYS_THREAD_EXIT: {
            if (!sched_current_is_thread()) {   /* the first thread: the process ends */
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            if (arg1 && (arg1 & 3u) == 0 && syscall_user_range_valid(regs, arg1, 4u)) {
                *(volatile unsigned int*)arg1 = 0;
                (void)sched_futex_wake((volatile unsigned int*)arg1, 0x7FFFFFFF);
            }
            sched_exit(0);
        }

        case SYS_FUTEX: {
            if ((arg1 & 3u) != 0 || !syscall_user_range_valid(regs, arg1, 4u)) {
                regs->eax = (unsigned int)-EFAULT;
            } else if (arg2 == 0u) {
                regs->eax = (unsigned int)sched_futex_wait((volatile unsigned int*)arg1, arg3, regs->esi);
            } else if (arg2 == 1u) {
                regs->eax = (unsigned int)sched_futex_wake((volatile unsigned int*)arg1, (int)arg3);
            } else {
                regs->eax = (unsigned int)-ENOSYS;
            }
            break;
        }

        case SYS_GETTID: {
            regs->eax = sched_current_pid() <= 1u &&
                        sched_get_current_vm_space()
                ? usercmd_current_pid() : sched_current_tid();
            break;
        }

        case SYS_FORK: {
            paging_space_t* cur_space = sched_get_current_vm_space();
            if (!cur_space) cur_space = paging_get_active_address_space();
            paging_space_t* child_space = paging_clone_address_space(cur_space);
            if (!child_space) {
                regs->eax = (unsigned int)-1;
                break;
            }
            unsigned int parent_pid = usercmd_current_pid();
            int child_pid = sched_spawn_user_fork("child", child_space, regs, parent_pid);
            if (child_pid < 0) {
                paging_destroy_address_space(child_space);
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_clone_process_fds(parent_pid, (unsigned int)child_pid);
            syscall_copy_cwd(parent_pid, (unsigned int)child_pid);
            usercmd_clone_task_context((unsigned int)child_pid, child_space);
            regs->eax = (unsigned int)child_pid;
            break;
        }

        case SYS_EXECVE: {
            /* Relative to this process's working directory, not the shell's. */
            char exec_path[VFS_PATH_MAX];
            if (sched_current_is_thread()) {   /* only a process's first thread may exec */
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            sched_end_group_threads(usercmd_current_pid());
            if (syscall_absolute_path((const char*)arg1, exec_path) != 0 ||
                usercmd_execve(exec_path, (char* const*)arg2,
                               (char* const*)arg3, regs) != 0) {
                regs->eax = (unsigned int)-1;
                break;
            }
            syscall_close_cloexec_fds(usercmd_current_pid());
            syscall_display_exec(usercmd_current_pid());
            break;
        }

        case SYS_WAITPID: {
            int status_value = 0;
            int* status_out = (int*)0;
            if (arg2) {
                if (!syscall_user_range_valid(regs, arg2, sizeof(status_value))) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                status_out = &status_value;
            }
            asm volatile("sti" ::: "memory");
            /* Wait in steps so Ctrl+C (or Ctrl+Alt+Backspace) can stop a
             * foreground program that waits for a child. */
            int res;
            for (;;) {
                res = sched_waitpid(usercmd_current_pid(), (int)arg1, status_out, (int)arg3 | 1);
                if (res != 0 || ((int)arg3 & 1)) break;
                if (usercmd_wait_interrupted()) {
                    res = -EINTR;
                    break;
                }
                sched_sleep_ms(5u);
            }
            asm volatile("cli" ::: "memory");
            if (res > 0) usercmd_forget_task_context((unsigned int)res);
            if (res > 0 && arg2) {
                if (!paging_user_range_valid(arg2, sizeof(status_value))) {
                    regs->eax = (unsigned int)-1;
                    break;
                }
                *(int*)arg2 = status_value;
            }
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_WAIT: {
            int* status = (int*)arg1;
            regs->eax = (unsigned int)usercmd_wait(status);
            break;
        }

        case SYS_GET_TICKS_MS: {
            regs->eax = idt_get_millis();
            break;
        }

        case SYS_SLEEP: {
            asm volatile("sti" ::: "memory");
            /* Timer-based sleep; the old busy loop ran far too fast. */
            sched_sleep_ms((arg1 > 4000000u ? 4000000u : arg1) * 1000u);
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_MSLEEP: {
            asm volatile("sti" ::: "memory");
            sched_sleep_ms(arg1);
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_YIELD: {
            asm volatile("sti" ::: "memory");
            sched_yield();
            asm volatile("cli" ::: "memory");
            regs->eax = 0;
            break;
        }

        case SYS_GETUID: regs->eax = permissions_uid(); break;

        case SYS_GETGID: regs->eax = permissions_gid(); break;

        case SYS_GETPPID: {
            /* A forked task's parent; the foreground program (and an
             * orphan) belongs to the shell, process 1. */
            unsigned int parent = sched_current_parent_pid();
            regs->eax = parent ? parent : 1;
            break;
        }

        case SYS_GETPID: {
            unsigned int pid = usercmd_current_pid();
            /* The kernel/shell is process 1. */
            regs->eax = pid ? pid : 1;
            break;
        }

        case SYS_UMASK: regs->eax = permissions_set_umask(arg1); break;

        case SYS_SETUID: regs->eax = (unsigned int)permissions_set_uid(arg1); break;

        case SYS_SETGID: regs->eax = (unsigned int)permissions_set_gid(arg1); break;

        case SYS_TIME: {
            unsigned int seconds;
            rtc_now(&seconds, (unsigned int*)0);
            if (arg1) *(unsigned int*)arg1 = seconds;
            regs->eax = seconds;
            break;
        }

        case SYS_GETTIMEOFDAY: {
            unsigned int seconds, micro;
            rtc_now(&seconds, &micro);
            if (arg1) {
                ((unsigned int*)arg1)[0] = seconds;
                ((unsigned int*)arg1)[1] = micro;
            }
            if (arg2) {   /* struct timezone: UTC */
                ((int*)arg2)[0] = 0;
                ((int*)arg2)[1] = 0;
            }
            regs->eax = 0;
            break;
        }

        case SYS_CLOCK_GETTIME: {
            /* 0 REALTIME; 1 MONOTONIC, 4 MONOTONIC_RAW, 7 BOOTTIME (since boot) */
            unsigned int* ts = (unsigned int*)arg2;
            if (arg1 == 0) {
                unsigned int seconds, micro;
                rtc_now(&seconds, &micro);
                ts[0] = seconds;
                ts[1] = micro * 1000u;
                regs->eax = 0;
            } else if (arg1 == 1 || arg1 == 4 || arg1 == 7) {
                unsigned int ms = idt_get_millis();
                ts[0] = ms / 1000u;
                ts[1] = (ms % 1000u) * 1000000u;
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-22;  /* EINVAL */
            }
            break;
        }

        case SYS_GETRANDOM: {
            /* Flags (GRND_NONBLOCK, GRND_RANDOM) need no special handling: the
             * generator is seeded during boot and never blocks. */
            if (arg2) random_get_bytes((void*)arg1, arg2);
            regs->eax = arg2;
            break;
        }

        case SYS_REBOOT: {
            /* Linux's magic numbers guard against a stray call. The identity
             * is system-wide (permissions.c), so whoever is logged in - the
             * desktop session's user - may do this, as may root. */
            if (arg1 != LINUX_REBOOT_MAGIC1 ||
                (arg2 != LINUX_REBOOT_MAGIC2 && arg2 != LINUX_REBOOT_MAGIC2A && arg2 != LINUX_REBOOT_MAGIC2B &&
                 arg2 != LINUX_REBOOT_MAGIC2C)) {
                regs->eax = (unsigned int)-22; /* EINVAL */
                break;
            }
            if (arg3 == LINUX_REBOOT_CMD_RESTART) system_power(POWER_RESTART);
            if (arg3 == LINUX_REBOOT_CMD_POWER_OFF || arg3 == LINUX_REBOOT_CMD_HALT) system_power(POWER_OFF);
            regs->eax = (unsigned int)-22;
            break;
        }
    }
}
