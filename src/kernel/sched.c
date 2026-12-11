#include "sched.h"
#include "gdt.h"
#include "idt.h"
#include "heap.h"
#include "cykastd.h"

typedef struct {
    unsigned int pid;
    unsigned int parent_pid;
    task_state_t state;
    char name[24];
    unsigned int kernel_esp;
    void* kernel_stack;
    unsigned int kernel_stack_top;
    unsigned int sleep_until_ms;
    unsigned int quantum;
    unsigned int total_ticks;
    int exit_code;
    int is_idle;
    unsigned int tls_base;
    paging_space_t* vm_space;
    int in_syscall;     /* running a system call: not preempted, may sleep */
    int kill_requested; /* exit status to end with at the next return to user mode or wait; 0: none */
    unsigned int tgid;  /* a user thread: the process it belongs to; 0 for a process's own task */
    unsigned int futex_addr;   /* blocked in futex_wait on this word of vm_space; 0: not waiting */
    int futex_woken;
    unsigned int signal_pending;
    unsigned int signal_mask;
    unsigned int sigsuspend_old_mask;
    int sigsuspend_active;
    sched_signal_action_t signal_actions[32];
} task_t;

/* g_task_capacity slots from page frames (sched_init); loops look only at
 * the slots below g_task_high, one past the highest slot ever used. */
static task_t* g_tasks;
static unsigned int g_task_capacity;
static unsigned int g_task_high;
/* x87/SSE register state of each task slot (FXSAVE layout, 16-byte aligned).
 * User programs use SSE2, so the registers are swapped on every task switch. */
static unsigned char (*g_fpu_state)[512];
static unsigned char g_fpu_initial[512] __attribute__((aligned(16)));
static task_t* g_current_task;
static task_t* g_idle_task;
static unsigned int g_next_pid = 2;
static volatile int g_preempt_depth;
static int g_sched_initialized;

extern void sched_context_switch(unsigned int* old_esp, unsigned int new_esp);

__asm__(
    ".text\n"
    ".align 4\n"
    ".global sched_context_switch\n"
    "sched_context_switch:\n"
    "    movl 4(%esp), %eax\n"
    "    movl 8(%esp), %edx\n"
    "    pushl %ebp\n"
    "    pushl %ebx\n"
    "    pushl %esi\n"
    "    pushl %edi\n"
    "    movl %esp, (%eax)\n"
    "    movl %edx, %esp\n"
    "    popl %edi\n"
    "    popl %esi\n"
    "    popl %ebx\n"
    "    popl %ebp\n"
    "    ret\n"
    ".global fork_child_iret_trampoline\n"
    "fork_child_iret_trampoline:\n"
    "    popl %eax\n"
    "    movw %ax, %gs\n"
    "    popl %eax\n"
    "    movw %ax, %fs\n"
    "    popl %eax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    popa\n"
    "    addl $8, %esp\n"
    "    iret\n"
);
extern void fork_child_iret_trampoline(void);

static unsigned int irq_save(void) {
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static void irq_restore(unsigned int flags) {
    if (flags & (1u << 9)) {
        __asm__ volatile("sti" ::: "memory");
    }
}

static inline unsigned int task_slot(const task_t* t) {
    return (unsigned int)(t - g_tasks);
}

static inline void fpu_save(unsigned char* area) {
    __asm__ volatile("fxsave (%0)" : : "r"(area) : "memory");
}

static inline void fpu_restore(const unsigned char* area) {
    __asm__ volatile("fxrstor (%0)" : : "r"(area) : "memory");
}

/* Process IDs for every kind of task (kernel threads, forked processes and
 * foreground programs) come from this one counter, so they never collide. */
unsigned int sched_alloc_pid(void) {
    unsigned int flags = irq_save();
    unsigned int pid = g_next_pid++;
    if (g_next_pid < 2u) g_next_pid = 2u;
    irq_restore(flags);
    return pid;
}

static void sched_copy_name(char* dst, const char* src, unsigned int max_len) {
    unsigned int i = 0;
    if (src) {
        while (src[i] && i + 1u < max_len) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void sched_idle_loop(void* arg) {
    (void)arg;
    for (;;) {
        __asm__ volatile("sti; hlt");
    }
}

static void sched_thread_trampoline(void (*entry)(void*), void* arg) {
    __asm__ volatile("sti" ::: "memory");
    if (entry) entry(arg);
    sched_exit(0);
}

/* A free task slot (raising g_task_high to cover it), or -1. */
static int sched_free_slot_locked(void) {
    for (unsigned int i = 1; i < g_task_capacity; i++) {
        if (g_tasks[i].state != TASK_UNUSED) continue;
        if (i >= g_task_high) g_task_high = i + 1u;
        return (int)i;
    }
    return -1;
}

static void* sched_stack_alloc(void) {
    return paging_alloc_kernel_pages(SCHED_STACK_SIZE / 4096u);
}

static void sched_stack_free(void* stack) {
    paging_free_kernel_pages(stack, SCHED_STACK_SIZE / 4096u);
}

unsigned int sched_task_capacity(void) {
    return g_task_capacity;
}

static void sched_reap_zombies_locked(void) {
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t->state == TASK_ZOMBIE && t != g_current_task && t->kernel_stack && t->parent_pid == 0) {
            void* stack = t->kernel_stack;
            memset(t, 0, sizeof(*t));
            sched_stack_free(stack);
        }
    }
}

static task_t* sched_pick_next_locked(void) {
    unsigned int current_idx = (unsigned int)(g_current_task - g_tasks);
    for (unsigned int offset = 1; offset <= g_task_high; offset++) {
        unsigned int idx = (current_idx + offset) % g_task_high;
        task_t* candidate = &g_tasks[idx];
        if (candidate->state == TASK_READY && !candidate->is_idle) {
            return candidate;
        }
    }
    if (g_current_task->state == TASK_RUNNING && !g_current_task->is_idle) {
        return g_current_task;
    }
    if (g_idle_task && (g_idle_task->state == TASK_READY || g_idle_task == g_current_task)) {
        return g_idle_task;
    }
    return g_current_task;
}

static void sched_schedule_locked(void) {
    if (!g_sched_initialized || !g_current_task) return;
    task_t* prev = g_current_task;
    task_t* next = sched_pick_next_locked();
    if (!next || next == prev) {
        if (prev->state == TASK_READY) prev->state = TASK_RUNNING;
        return;
    }

    if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
    }
    next->state = TASK_RUNNING;
    next->quantum = SCHED_TIME_SLICE_MS;
    g_current_task = next;

    if (next->kernel_stack_top) {
        gdt_set_kernel_stack(next->kernel_stack_top);
    }
    gdt_set_user_tls_base(next->tls_base);
    paging_switch_address_space(next->vm_space);
    fpu_save(g_fpu_state[task_slot(prev)]);
    fpu_restore(g_fpu_state[task_slot(next)]);
    sched_context_switch(&prev->kernel_esp, next->kernel_esp);
}

void sched_init(void) {
    unsigned int flags = irq_save();
    g_preempt_depth = 0;

    if (!g_tasks) {
        unsigned int total = 0, free_pages = 0;
        paging_memory_pages(&total, &free_pages);
        unsigned int capacity = total / SCHED_RAM_PER_TASK_PAGES;
        if (capacity < SCHED_TASKS_MIN) capacity = SCHED_TASKS_MIN;
        if (capacity > SCHED_TASKS_MAX) capacity = SCHED_TASKS_MAX;
        unsigned int task_pages = (capacity * sizeof(task_t) + 4095u) / 4096u;
        unsigned int fpu_pages = (capacity * 512u + 4095u) / 4096u;
        g_tasks = (task_t*)paging_alloc_kernel_pages(task_pages);
        g_fpu_state = (unsigned char (*)[512])paging_alloc_kernel_pages(fpu_pages);
        if (!g_tasks || !g_fpu_state) {
            print_string("[SCHED] Out of memory for the task table\n");
            for (;;) __asm__ volatile("cli; hlt");
        }
        g_task_capacity = capacity;
    }
    memset(g_tasks, 0, g_task_capacity * sizeof(task_t));
    g_task_high = 1;

    /* Default x87/SSE state for new kernel threads; task 0 keeps running
     * with it too (nothing has used floating point this early). */
    unsigned int mxcsr = 0x1F80u; /* all exceptions masked, round to nearest */
    __asm__ volatile("fninit; ldmxcsr %0" : : "m"(mxcsr));
    fpu_save(g_fpu_initial);
    fpu_save(g_fpu_state[0]);

    g_tasks[0].pid = 1;
    g_tasks[0].state = TASK_RUNNING;
    sched_copy_name(g_tasks[0].name, "kernel", sizeof(g_tasks[0].name));
    g_tasks[0].kernel_stack = (void*)0;
    g_tasks[0].kernel_stack_top = gdt_get_kernel_stack();
    g_tasks[0].quantum = SCHED_TIME_SLICE_MS;
    g_tasks[0].is_idle = 0;
    g_current_task = &g_tasks[0];
    g_next_pid = 2;
    g_sched_initialized = 1;

    int idle_pid = sched_spawn_kernel("idle", sched_idle_loop, (void*)0);
    if (idle_pid > 0) {
        for (unsigned int i = 0; i < g_task_high; i++) {
            if (g_tasks[i].pid == (unsigned int)idle_pid) {
                g_tasks[i].is_idle = 1;
                g_idle_task = &g_tasks[i];
                break;
            }
        }
    }
    irq_restore(flags);
}

int sched_spawn_kernel(const char* name, void (*entry)(void*), void* arg) {
    if (!g_sched_initialized || !entry) return -1;

    unsigned int flags = irq_save();
    sched_reap_zombies_locked();

    int slot = sched_free_slot_locked();
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }

    void* stack = sched_stack_alloc();   /* outlives the parent */
    if (!stack) {
        irq_restore(flags);
        return -1;
    }

    task_t* t = &g_tasks[slot];
    memset(t, 0, sizeof(*t));
    t->pid = g_next_pid++;
    if (g_next_pid < 2u) g_next_pid = 2u;
    t->state = TASK_READY;
    sched_copy_name(t->name, name ? name : "kthread", sizeof(t->name));
    t->kernel_stack = stack;
    t->kernel_stack_top = ((unsigned int)stack + SCHED_STACK_SIZE) & ~0xFu;
    t->quantum = SCHED_TIME_SLICE_MS;
    memcpy(g_fpu_state[slot], g_fpu_initial, sizeof(g_fpu_initial));

    unsigned int* sp = (unsigned int*)t->kernel_stack_top;
    *--sp = (unsigned int)arg;
    *--sp = (unsigned int)entry;
    *--sp = 0u; /* dummy return address for sched_thread_trampoline */
    *--sp = (unsigned int)sched_thread_trampoline;
    *--sp = 0u; /* ebp */
    *--sp = 0u; /* ebx */
    *--sp = 0u; /* esi */
    *--sp = 0u; /* edi */
    t->kernel_esp = (unsigned int)sp;

    int pid = (int)t->pid;
    irq_restore(flags);
    return pid;
}

/* Children outlive their parent without a waiter: hand them to nobody
 * (parent 0) so the reaper frees them once they finish. */
static void sched_orphan_children_locked(unsigned int parent_pid) {
    for (unsigned int i = 1; i < g_task_high; i++) {
        if (g_tasks[i].state != TASK_UNUSED && g_tasks[i].parent_pid == parent_pid)
            g_tasks[i].parent_pid = 0;
    }
}

void sched_orphan_children(unsigned int parent_pid) {
    if (!g_sched_initialized || parent_pid <= 1u) return;
    unsigned int flags = irq_save();
    sched_orphan_children_locked(parent_pid);
    sched_reap_zombies_locked();
    irq_restore(flags);
}

int sched_pid_alive(unsigned int pid) {
    if (!g_sched_initialized || pid == 0) return 0;
    unsigned int flags = irq_save();
    int alive = 0;
    for (unsigned int i = 0; i < g_task_high; i++) {
        if (g_tasks[i].state != TASK_UNUSED && (g_tasks[i].pid == pid || g_tasks[i].tgid == pid)) {
            alive = 1;
            break;
        }
    }
    irq_restore(flags);
    return alive;
}

void sched_kill_user_tasks(void) { sched_kill_user_tasks_except(0); }

void sched_kill_user_tasks_except(unsigned int pid) {
    if (!g_sched_initialized) return;
    unsigned int flags = irq_save();
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t->state == TASK_UNUSED || t->state == TASK_ZOMBIE || !t->vm_space || t->pid <= 1u)
            continue;
        if (pid && (t->pid == pid || t->tgid == pid)) continue;
        t->kill_requested = 128 + 9;
        if (t->state == TASK_BLOCKED) t->state = TASK_READY;   /* cut a sleep short */
    }
    irq_restore(flags);
}

int sched_user_tasks_alive(unsigned int pid) {
    if (!g_sched_initialized) return 0;
    int n = 0;
    unsigned int flags = irq_save();
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t->state == TASK_UNUSED || t->state == TASK_ZOMBIE || !t->vm_space || t->pid <= 1u) continue;
        if (pid && (t->pid == pid || t->tgid == pid)) continue;
        n++;
    }
    irq_restore(flags);
    return n;
}

int sched_kill_task(unsigned int pid, int exit_status) {
    if (!g_sched_initialized || pid <= 1u || exit_status <= 0) return -1;
    unsigned int flags = irq_save();
    int found = -1;
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if ((t->pid != pid && t->tgid != pid) || t->state == TASK_UNUSED || t->state == TASK_ZOMBIE ||
            !t->vm_space) continue;
        if (!t->kill_requested) t->kill_requested = exit_status;
        if (t->state == TASK_BLOCKED) t->state = TASK_READY;
        found = 0;
    }
    irq_restore(flags);
    return found;
}

int sched_current_kill_requested(void) {
    return g_current_task ? g_current_task->kill_requested : 0;
}

void sched_exit(int exit_code) {
    (void)irq_save();
    if (!g_sched_initialized || !g_current_task || g_current_task == &g_tasks[0]) {
        for (;;) __asm__ volatile("sti; hlt");
    }
    sched_orphan_children_locked(g_current_task->pid);
    g_current_task->exit_code = exit_code;
    g_current_task->state = TASK_ZOMBIE;
    sched_schedule_locked();
    for (;;) __asm__ volatile("sti; hlt");
}

void sched_yield(void) {
    if (!g_sched_initialized) return;
    unsigned int flags = irq_save();
    if (g_preempt_depth == 0) {
        sched_schedule_locked();
    }
    irq_restore(flags);
}

void sched_sleep_ms(unsigned int ms) {
    if (ms == 0) return;
    if (!g_sched_initialized || !g_current_task || g_preempt_depth > 0) {
        /* The timer interrupt advances the clock: halting with interrupts
         * disabled would never wake up. */
        unsigned int flags;
        __asm__ volatile("pushfl; popl %0" : "=r"(flags) :: "memory");
        if (!idt_is_ready()) return; /* no timer yet: nothing could wake us */
        __asm__ volatile("sti" ::: "memory");
        unsigned int start = idt_get_millis();
        while ((unsigned int)(idt_get_millis() - start) < ms) {
            __asm__ volatile("hlt" ::: "memory");
        }
        if (!(flags & (1u << 9))) __asm__ volatile("cli" ::: "memory");
        return;
    }

    unsigned int flags = irq_save();
    g_current_task->sleep_until_ms = idt_get_millis() + ms;
    g_current_task->state = TASK_BLOCKED;
    sched_schedule_locked();
    irq_restore(flags);
}

void sched_tick_from_irq(void) {
    if (!g_sched_initialized || !g_current_task) return;

    unsigned int now = idt_get_millis();
    for (unsigned int i = 0; i < g_task_high; i++) {
        if (g_tasks[i].state == TASK_BLOCKED &&
            (int)(now - g_tasks[i].sleep_until_ms) >= 0) {
            g_tasks[i].state = TASK_READY;
        }
    }

    g_current_task->total_ticks++;
    /* System calls run with interrupts enabled so the clock and devices are
     * serviced, but the task is only switched away when it sleeps. */
    if (g_preempt_depth > 0 || g_current_task->in_syscall) return;

    if (g_current_task->quantum > 0) {
        g_current_task->quantum--;
    }
    if (g_current_task->quantum == 0) {
        g_current_task->quantum = SCHED_TIME_SLICE_MS;
        sched_schedule_locked();
    }
}

void sched_syscall_enter(void) {
    if (g_current_task) g_current_task->in_syscall = 1;
}

void sched_syscall_leave(void) {
    if (g_current_task) g_current_task->in_syscall = 0;
}

void sched_preempt_disable(void) {
    g_preempt_depth++;
}

void sched_preempt_enable(void) {
    if (g_preempt_depth > 0) g_preempt_depth--;
}

void sched_set_current_vm_space(paging_space_t* space) {
    if (g_current_task) {
        g_current_task->vm_space = space;
    }
}

void sched_set_current_tls_base(unsigned int tls_base) {
    if (g_current_task) {
        g_current_task->tls_base = tls_base;
        gdt_set_user_tls_base(tls_base);
    }
}

paging_space_t* sched_get_current_vm_space(void) {
    return g_current_task ? g_current_task->vm_space : (void*)0;
}

int sched_spawn_user_fork(const char* name, paging_space_t* vm_space,
                          const registers_t* child_regs, unsigned int parent_pid) {
    if (!g_sched_initialized || !vm_space || !child_regs) return -1;

    unsigned int flags = irq_save();
    sched_reap_zombies_locked();

    int slot = sched_free_slot_locked();
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }

    void* stack = sched_stack_alloc();   /* outlives the parent */
    if (!stack) {
        irq_restore(flags);
        return -1;
    }

    unsigned int stack_top = ((unsigned int)stack + SCHED_STACK_SIZE) & ~0xFu;
    unsigned int* sp = (unsigned int*)stack_top;

    /* Copy registers_t onto child's kernel stack for fork_child_iret_trampoline */
    sp -= sizeof(registers_t) / sizeof(unsigned int);
    registers_t* frame = (registers_t*)sp;
    *frame = *child_regs;
    frame->eax = 0; /* Child receives 0 from fork() */

    /* sched_context_switch pops edi, esi, ebx, ebp, then ret -> fork_child_iret_trampoline */
    *(--sp) = (unsigned int)fork_child_iret_trampoline;
    *(--sp) = 0; /* ebp */
    *(--sp) = 0; /* ebx */
    *(--sp) = 0; /* esi */
    *(--sp) = 0; /* edi */

    task_t* t = &g_tasks[slot];
    memset(t, 0, sizeof(*t));
    t->pid = g_next_pid++;
    if (g_next_pid < 2u) g_next_pid = 2u;
    t->parent_pid = parent_pid;
    /* The child starts with the parent's floating-point registers, which are
     * still live in the CPU (the kernel itself does not use the FPU). */
    fpu_save(g_fpu_state[slot]);
    t->state = TASK_READY;
    sched_copy_name(t->name, name ? name : "forked", sizeof(t->name));
    t->kernel_stack = stack;
    t->kernel_stack_top = stack_top;
    t->kernel_esp = (unsigned int)sp;
    t->quantum = SCHED_TIME_SLICE_MS;
    t->tls_base = g_current_task ? g_current_task->tls_base : 0;
    t->vm_space = vm_space;
    if (g_current_task) {
        memcpy(t->signal_actions, g_current_task->signal_actions, sizeof(t->signal_actions));
        t->signal_mask = g_current_task->signal_mask;
    }

    int pid = (int)t->pid;
    irq_restore(flags);
    return pid;
}

/* A new thread of the current process, entering user mode with `regs`
 * (the caller sets eip, esp and eax). It shares the address space, starts
 * with a clean FPU state and is reaped by itself when it ends. */
int sched_spawn_user_thread(const registers_t* regs, unsigned int tgid, unsigned int tls_base) {
    if (!g_sched_initialized || !regs || !g_current_task || !g_current_task->vm_space || tgid <= 1u) return -1;

    unsigned int flags = irq_save();
    sched_reap_zombies_locked();
    int slot = sched_free_slot_locked();
    void* stack = slot >= 0 ? sched_stack_alloc() : (void*)0;
    if (!stack) {
        irq_restore(flags);
        return -1;
    }
    unsigned int stack_top = ((unsigned int)stack + SCHED_STACK_SIZE) & ~0xFu;
    unsigned int* sp = (unsigned int*)stack_top;
    sp -= sizeof(registers_t) / sizeof(unsigned int);
    *(registers_t*)sp = *regs;
    *(--sp) = (unsigned int)fork_child_iret_trampoline;
    *(--sp) = 0; /* ebp */
    *(--sp) = 0; /* ebx */
    *(--sp) = 0; /* esi */
    *(--sp) = 0; /* edi */

    task_t* t = &g_tasks[slot];
    memset(t, 0, sizeof(*t));
    t->pid = g_next_pid++;
    if (g_next_pid < 2u) g_next_pid = 2u;
    t->tgid = tgid;
    memcpy(g_fpu_state[slot], g_fpu_initial, sizeof(g_fpu_initial));
    t->state = TASK_READY;
    sched_copy_name(t->name, g_current_task->name, sizeof(t->name));
    t->kernel_stack = stack;
    t->kernel_stack_top = stack_top;
    t->kernel_esp = (unsigned int)sp;
    t->quantum = SCHED_TIME_SLICE_MS;
    t->tls_base = tls_base;
    t->vm_space = g_current_task->vm_space;
    task_t* leader = g_current_task;
    if (leader->tgid) {
        for (unsigned int i = 1; i < g_task_high; i++) {
            if (g_tasks[i].pid == leader->tgid && g_tasks[i].state != TASK_UNUSED) {
                leader = &g_tasks[i];
                break;
            }
        }
    }
    memcpy(t->signal_actions, leader->signal_actions, sizeof(t->signal_actions));
    t->signal_mask = g_current_task->signal_mask;
    int tid = (int)t->pid;
    irq_restore(flags);
    return tid;
}

/* Live threads of process `tgid` other than the current task. */
static int sched_group_count_locked(unsigned int tgid) {
    int count = 0;
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t != g_current_task && t->tgid == tgid && t->state != TASK_UNUSED && t->state != TASK_ZOMBIE)
            count++;
    }
    return count;
}

/* Ends every other thread of process `tgid` before its address space goes
 * away (exit, execve). Threads stop at their next return to user mode; one
 * still asleep in the kernel after a grace period is ended where it is
 * (the only CPU is ours, so it is not running). */
void sched_end_group_threads(unsigned int tgid) {
    if (!g_sched_initialized || tgid <= 1u) return;
    unsigned int flags = irq_save();
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t == g_current_task || t->tgid != tgid || t->state == TASK_UNUSED || t->state == TASK_ZOMBIE) continue;
        if (!t->kill_requested) t->kill_requested = 128 + 9;
        if (t->state == TASK_BLOCKED) t->state = TASK_READY;
    }
    irq_restore(flags);
    for (int waited = 0; waited < 50; waited++) {
        flags = irq_save();
        int left = sched_group_count_locked(tgid);
        irq_restore(flags);
        if (!left) return;
        sched_sleep_ms(1u);
    }
    flags = irq_save();
    for (unsigned int i = 1; i < g_task_high; i++) {
        task_t* t = &g_tasks[i];
        if (t == g_current_task || t->tgid != tgid || t->state == TASK_UNUSED || t->state == TASK_ZOMBIE) continue;
        t->state = TASK_ZOMBIE;
        t->vm_space = (void*)0;
    }
    sched_reap_zombies_locked();
    irq_restore(flags);
}

/* futex: block while the user word `addr` (current address space) holds
 * `expected`, until futex_wake, the timeout (0: none) or a kill. */
int sched_futex_wait(volatile unsigned int* addr, unsigned int expected, unsigned int timeout_ms) {
    if (!g_sched_initialized || !g_current_task) return -22;   /* EINVAL */
    unsigned int flags = irq_save();
    if (*addr != expected) {
        irq_restore(flags);
        return -11;   /* EAGAIN */
    }
    if (g_current_task->kill_requested) {
        irq_restore(flags);
        return -4;    /* EINTR */
    }
    g_current_task->futex_addr = (unsigned int)addr;
    g_current_task->futex_woken = 0;
    g_current_task->sleep_until_ms = idt_get_millis() + (timeout_ms ? timeout_ms : 0x7FFFFFFFu);
    g_current_task->state = TASK_BLOCKED;
    sched_schedule_locked();
    int woken = g_current_task->futex_woken;
    g_current_task->futex_addr = 0;
    g_current_task->futex_woken = 0;
    irq_restore(flags);
    if (woken) return 0;
    if (g_current_task->kill_requested ||
        (g_current_task->signal_pending & ~g_current_task->signal_mask))
        return -4;    /* EINTR */
    return -110;      /* ETIMEDOUT */
}

int sched_futex_wake(volatile unsigned int* addr, int count) {
    if (!g_sched_initialized || !g_current_task) return 0;
    unsigned int flags = irq_save();
    paging_space_t* space = g_current_task->vm_space;
    int woken = 0;
    for (unsigned int i = 0; i < g_task_high && woken < count; i++) {
        task_t* t = &g_tasks[i];
        if (t->state != TASK_BLOCKED || t->futex_addr != (unsigned int)addr || t->vm_space != space) continue;
        t->futex_addr = 0;
        t->futex_woken = 1;
        t->state = TASK_READY;
        woken++;
    }
    irq_restore(flags);
    return woken;
}

int sched_waitpid(unsigned int parent_pid, int target_pid, int* status_out, int options) {
    if (!g_sched_initialized) return -1;

    for (;;) {
        unsigned int flags = irq_save();
        int has_matching_child = 0;

        for (unsigned int i = 1; i < g_task_high; i++) {
            task_t* t = &g_tasks[i];
            if (t->state == TASK_UNUSED || t->parent_pid != parent_pid) continue;
            if (target_pid > 0 && (int)t->pid != target_pid) continue;

            has_matching_child = 1;
            if (t->state == TASK_ZOMBIE) {
                int child_pid = (int)t->pid;
                int exit_code = t->exit_code;
                void* stack = t->kernel_stack;
                memset(t, 0, sizeof(*t));
                irq_restore(flags);
                sched_stack_free(stack);
                if (status_out) *status_out = (exit_code & 0xFF) << 8;
                return child_pid;
            }
        }
        irq_restore(flags);

        if (!has_matching_child) return -1;
        if (options & 1) return 0; /* WNOHANG */
        sched_sleep_ms(5u);
    }
}

/* The process ID: a user thread answers for the process it belongs to,
 * so descriptors, memory and the working directory are shared. */
unsigned int sched_current_pid(void) {
    if (!g_current_task) return 1u;
    return g_current_task->tgid ? g_current_task->tgid : g_current_task->pid;
}

unsigned int sched_current_tid(void) {
    return g_current_task ? g_current_task->pid : 1u;
}

int sched_current_is_thread(void) {
    return g_current_task && g_current_task->tgid != 0;
}

unsigned int sched_current_parent_pid(void) {
    return (g_current_task && g_current_task->pid > 1u) ? g_current_task->parent_pid : 0u;
}

int sched_list_tasks(sched_task_info_t* out, int max_tasks) {
    if (!out || max_tasks <= 0) return 0;
    unsigned int flags = irq_save();
    sched_reap_zombies_locked();
    int count = 0;
    for (unsigned int i = 0; i < g_task_high && count < max_tasks; i++) {
        if (g_tasks[i].state == TASK_UNUSED) continue;
        out[count].pid = g_tasks[i].pid;
        out[count].state = (unsigned int)g_tasks[i].state;
        sched_copy_name(out[count].name, g_tasks[i].name, sizeof(out[count].name));
        out[count].total_ticks = g_tasks[i].total_ticks;
        count++;
    }
    irq_restore(flags);
    return count;
}

static task_t* sched_signal_leader_locked(task_t* task) {
    unsigned int pid = task->tgid ? task->tgid : task->pid;
    for (unsigned int i = 0; i < g_task_high; i++) {
        if (g_tasks[i].pid == pid && g_tasks[i].state != TASK_UNUSED)
            return &g_tasks[i];
    }
    if (task->tgid) {
        for (unsigned int i = 0; i < g_task_high; i++) {
            if (g_tasks[i].tgid == task->tgid && g_tasks[i].state != TASK_UNUSED)
                return &g_tasks[i];
        }
    }
    return task;
}

int sched_signal_action(int signal, const sched_signal_action_t* action,
                        sched_signal_action_t* old_action) {
    if (!g_current_task || signal < 1 || signal >= 32 || signal == 9 || signal == 19)
        return -22;
    unsigned int flags = irq_save();
    task_t* leader = sched_signal_leader_locked(g_current_task);
    if (old_action) *old_action = leader->signal_actions[signal];
    if (action) {
        for (unsigned int i = 0; i < g_task_high; i++) {
            task_t* task = &g_tasks[i];
            if (task->state == TASK_UNUSED) continue;
            if (task == leader || task->tgid == leader->pid ||
                (leader->vm_space && task->vm_space == leader->vm_space))
                task->signal_actions[signal] = *action;
        }
    }
    irq_restore(flags);
    return 0;
}

int sched_signal_mask(int how, unsigned int set, unsigned int* old_set) {
    if (!g_current_task) return -22;
    unsigned int flags = irq_save();
    if (old_set) *old_set = g_current_task->signal_mask;
    if (how == -1) {
        irq_restore(flags);
        return 0;
    }
    set &= ~((1u << 9) | (1u << 19));
    switch (how) {
        case 0: g_current_task->signal_mask |= set; break; /* SIG_BLOCK */
        case 1: g_current_task->signal_mask &= ~set; break; /* SIG_UNBLOCK */
        case 2: g_current_task->signal_mask = set; break; /* SIG_SETMASK */
        default:
            irq_restore(flags);
            return -22;
    }
    if (g_current_task->state == TASK_BLOCKED &&
        (g_current_task->signal_pending & ~g_current_task->signal_mask))
        g_current_task->state = TASK_READY;
    irq_restore(flags);
    return 0;
}

unsigned int sched_signal_pending(void) {
    if (!g_current_task) return 0;
    unsigned int flags = irq_save();
    unsigned int pending = g_current_task->signal_pending & g_current_task->signal_mask;
    irq_restore(flags);
    return pending;
}

int sched_signal_suspend(unsigned int mask, unsigned int* old_mask) {
    if (!g_current_task) return -22;
    unsigned int flags = irq_save();
    task_t* task = g_current_task;
    if (old_mask) *old_mask = task->signal_mask;
    task->sigsuspend_old_mask = task->signal_mask;
    task->sigsuspend_active = 1;
    task->signal_mask = mask & ~((1u << 9) | (1u << 19));
    while (!(task->signal_pending & ~task->signal_mask)) {
        task->state = TASK_BLOCKED;
        sched_schedule_locked();
    }
    irq_restore(flags);
    return -4; /* EINTR */
}

int sched_signal_send(unsigned int target, int signal, int thread_directed) {
    if (signal < 0 || signal >= 32) return -22;
    if (!target) return -3;
    unsigned int flags = irq_save();
    task_t* selected = (task_t*)0;
    if (thread_directed) {
        for (unsigned int i = 0; i < g_task_high; i++) {
            task_t* task = &g_tasks[i];
            if (task->pid == target && task->state != TASK_UNUSED &&
                task->state != TASK_ZOMBIE && task->vm_space) {
                selected = task;
                break;
            }
        }
    } else {
        task_t* fallback = (task_t*)0;
        for (unsigned int i = 0; i < g_task_high; i++) {
            task_t* task = &g_tasks[i];
            if ((task->pid != target && task->tgid != target) ||
                task->state == TASK_UNUSED || task->state == TASK_ZOMBIE || !task->vm_space)
                continue;
            if (!fallback) fallback = task;
            if (signal && !(task->signal_mask & (1u << signal))) {
                selected = task;
                break;
            }
        }
        if (!selected) selected = fallback;
    }
    if (!selected) {
        irq_restore(flags);
        return -3; /* ESRCH */
    }
    if (signal) {
        task_t* leader = sched_signal_leader_locked(selected);
        if (leader->signal_actions[signal].handler != 1u) {
            selected->signal_pending |= 1u << signal;
            if (selected->state == TASK_BLOCKED &&
                !(selected->signal_mask & (1u << signal)))
                selected->state = TASK_READY;
        }
    }
    irq_restore(flags);
    return 0;
}

int sched_signal_take(int* signal, sched_signal_action_t* action,
                      unsigned int* old_mask) {
    if (!g_current_task || !signal || !action || !old_mask) return 0;
    unsigned int flags = irq_save();
    task_t* task = g_current_task;
    unsigned int available = task->signal_pending & ~task->signal_mask;
    if (!available) {
        irq_restore(flags);
        return 0;
    }
    int number = 1;
    while (!(available & (1u << number))) number++;
    task->signal_pending &= ~(1u << number);
    task_t* leader = sched_signal_leader_locked(task);
    *action = leader->signal_actions[number];
    *old_mask = task->sigsuspend_active
        ? task->sigsuspend_old_mask : task->signal_mask;
    task->sigsuspend_active = 0;
    if (!(action->flags & 0x40000000u))
        task->signal_mask |= 1u << number;
    task->signal_mask |= action->mask & ~((1u << 9) | (1u << 19));
    if (action->flags & 0x80000000u) {
        sched_signal_action_t reset = {0, 0, 0, 0};
        for (unsigned int i = 0; i < g_task_high; i++) {
            task_t* member = &g_tasks[i];
            if (member->state == TASK_UNUSED) continue;
            if (member == leader ||
                member->tgid == (leader->tgid ? leader->tgid : leader->pid) ||
                (leader->vm_space && member->vm_space == leader->vm_space))
                member->signal_actions[number] = reset;
        }
    }
    *signal = number;
    irq_restore(flags);
    return 1;
}

void sched_signal_restore_mask(unsigned int mask) {
    if (!g_current_task) return;
    unsigned int flags = irq_save();
    g_current_task->signal_mask = mask & ~((1u << 9) | (1u << 19));
    irq_restore(flags);
}
