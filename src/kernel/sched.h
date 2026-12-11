#ifndef CYKOS_SCHED_H
#define CYKOS_SCHED_H

#include "paging.h"
#include "idt.h"

/* The task table holds every thread of every process. Its size is set at
 * boot from the RAM the page allocator manages: one task for each
 * SCHED_RAM_PER_TASK_PAGES pages, between SCHED_TASKS_MIN and
 * SCHED_TASKS_MAX. The table and each task's kernel stack come from page
 * frames, not the kernel heap. */
#define SCHED_TASKS_MIN          64u
#define SCHED_TASKS_MAX          1024u
#define SCHED_RAM_PER_TASK_PAGES 1024u   /* 4 MiB */
#define SCHED_TIME_SLICE_MS 10u
#define SCHED_STACK_SIZE    16384u   /* a multiple of the page size */

/* The number of task slots (fixed after sched_init). Tables kept per
 * task or per process elsewhere in the kernel use it as their size. */
unsigned int sched_task_capacity(void);

typedef enum {
    TASK_UNUSED = 0,
    TASK_READY,
    TASK_RUNNING,
    TASK_BLOCKED,
    TASK_ZOMBIE
} task_state_t;

typedef struct {
    unsigned int pid;
    unsigned int state;
    char name[24];
    unsigned int total_ticks;
} sched_task_info_t;

typedef struct {
    unsigned int handler;
    unsigned int mask;
    unsigned int flags;
    unsigned int restorer;
} sched_signal_action_t;

void sched_init(void);
int sched_spawn_kernel(const char* name, void (*entry)(void*), void* arg);
void sched_exit(int exit_code) __attribute__((noreturn));
void sched_yield(void);
void sched_sleep_ms(unsigned int ms);
void sched_tick_from_irq(void);
/* Bracket a system call: the task is not preempted in between (it still
 * yields when it sleeps), while interrupts stay enabled. */
void sched_syscall_enter(void);
void sched_syscall_leave(void);
void sched_preempt_disable(void);
void sched_preempt_enable(void);
void sched_set_current_vm_space(paging_space_t* space);
paging_space_t* sched_get_current_vm_space(void);
void sched_set_current_tls_base(unsigned int tls_base);
int sched_spawn_user_fork(const char* name, paging_space_t* vm_space,
                          const registers_t* child_regs, unsigned int parent_pid);
int sched_waitpid(unsigned int parent_pid, int target_pid, int* status_out, int options);
/* User threads: tasks sharing a process's address space and PID. */
int sched_spawn_user_thread(const registers_t* regs, unsigned int tgid, unsigned int tls_base);
void sched_end_group_threads(unsigned int tgid);
unsigned int sched_current_tid(void);
int sched_current_is_thread(void);
int sched_futex_wait(volatile unsigned int* addr, unsigned int expected, unsigned int timeout_ms);
int sched_futex_wake(volatile unsigned int* addr, int count);
unsigned int sched_current_pid(void);
/* The parent of the current forked task; 0 for the foreground program,
 * kernel tasks and orphans. */
unsigned int sched_current_parent_pid(void);
/* The system-wide process ID allocator (also used for foreground programs). */
unsigned int sched_alloc_pid(void);
/* Re-parents parent_pid's children to nobody so they are reaped on exit. */
void sched_orphan_children(unsigned int parent_pid);
int sched_pid_alive(unsigned int pid);
/* Asks every forked user task to end (Ctrl+Alt+Backspace): each one exits
 * with status 137 when it next returns to user mode or waits in the kernel. */
void sched_kill_user_tasks(void);
/* The same, sparing process `pid` (0: none) and its threads. */
void sched_kill_user_tasks_except(unsigned int pid);
/* How many user tasks besides process `pid`'s are still running. */
int sched_user_tasks_alive(unsigned int pid);
/* Asks one forked user task to end with `exit_status` (as above). */
int sched_kill_task(unsigned int pid, int exit_status);
/* The exit status the current task was asked to end with, or 0. */
int sched_current_kill_requested(void);
int sched_list_tasks(sched_task_info_t* out, int max_tasks);
int sched_signal_action(int signal, const sched_signal_action_t* action,
                        sched_signal_action_t* old_action);
int sched_signal_mask(int how, unsigned int set, unsigned int* old_set);
unsigned int sched_signal_pending(void);
int sched_signal_suspend(unsigned int mask, unsigned int* old_mask);
int sched_signal_send(unsigned int target, int signal, int thread_directed);
int sched_signal_take(int* signal, sched_signal_action_t* action,
                      unsigned int* old_mask);
void sched_signal_restore_mask(unsigned int mask);

#endif /* CYKOS_SCHED_H */
