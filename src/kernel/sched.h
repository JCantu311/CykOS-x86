#ifndef CYKOS_SCHED_H
#define CYKOS_SCHED_H

#include "paging.h"
#include "idt.h"

#define SCHED_MAX_TASKS     64
#define SCHED_TIME_SLICE_MS 10u
#define SCHED_STACK_SIZE    16384u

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
unsigned int sched_current_pid(void);
/* The system-wide process ID allocator (also used for foreground programs). */
unsigned int sched_alloc_pid(void);
/* Re-parents parent_pid's children to nobody so they are reaped on exit. */
void sched_orphan_children(unsigned int parent_pid);
int sched_pid_alive(unsigned int pid);
/* Asks every forked user task to end (Ctrl+Alt+Backspace): each one exits
 * with status 137 when it next returns to user mode or waits in the kernel. */
void sched_kill_user_tasks(void);
/* Asks one forked user task to end with `exit_status` (as above). */
int sched_kill_task(unsigned int pid, int exit_status);
/* The exit status the current task was asked to end with, or 0. */
int sched_current_kill_requested(void);
int sched_list_tasks(sched_task_info_t* out, int max_tasks);

#endif /* CYKOS_SCHED_H */
