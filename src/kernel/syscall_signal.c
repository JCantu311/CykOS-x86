/* Signals: delivering them to user handlers on the way back to user mode,
 * sigreturn, ending a process for a fatal signal or a CPU fault, and the
 * signal system calls. The pending and blocked sets and the actions live in
 * the scheduler (sched.c). */

#include "syscall.h"
#include "idt.h"
#include "cykastd.h"
#include "usercmd.h"
#include "paging.h"
#include "sched.h"
#include "gdt.h"
#include "terminal.h"
#include <stddef.h>

#include "syscall_internal.h"

static void syscall_signal_save_context(syscall_ucontext_t* context,
                                        const registers_t* regs,
                                        unsigned int old_mask) {
    memset(context, 0, sizeof(*context));
    context->mcontext.gregs[0] = regs->gs;
    context->mcontext.gregs[1] = regs->fs;
    context->mcontext.gregs[2] = GDT_USER_DATA;
    context->mcontext.gregs[3] = regs->ds;
    context->mcontext.gregs[4] = regs->edi;
    context->mcontext.gregs[5] = regs->esi;
    context->mcontext.gregs[6] = regs->ebp;
    context->mcontext.gregs[7] = regs->useresp;
    context->mcontext.gregs[8] = regs->ebx;
    context->mcontext.gregs[9] = regs->edx;
    context->mcontext.gregs[10] = regs->ecx;
    context->mcontext.gregs[11] = regs->eax;
    context->mcontext.gregs[12] = regs->int_no;
    context->mcontext.gregs[13] = regs->err_code;
    context->mcontext.gregs[14] = regs->eip;
    context->mcontext.gregs[15] = regs->cs;
    context->mcontext.gregs[16] = regs->eflags;
    context->mcontext.gregs[17] = regs->useresp;
    context->mcontext.gregs[18] = regs->ss;
    context->sigmask = old_mask;
}

static void syscall_signal_exit(int exit_code) __attribute__((noreturn));
static void syscall_signal_exit(int exit_code) {
    if (sched_current_pid() <= 1u && usercmd_is_app_started()) {
        usercmd_terminate(exit_code);
        for (;;) __asm__ volatile("sti; hlt");
    }
    syscall_exit_current_task(exit_code);
}

static void syscall_signal_deliver(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || !sched_get_current_vm_space())
        return;

    int signal;
    sched_signal_action_t action;
    unsigned int old_mask;
    while (sched_signal_take(&signal, &action, &old_mask)) {
        if (action.handler == 1u) {
            sched_signal_restore_mask(old_mask);
            continue;
        }
        if (action.handler == 0u) {
            if (signal == 17 || signal == 18 || signal == 23 || signal == 28) {
                sched_signal_restore_mask(old_mask);
                continue;
            }
            /* Signals that mean the program crashed (SIGILL, SIGTRAP, SIGABRT,
             * SIGBUS, SIGFPE, SIGSEGV, SIGSYS) are reported like CPU faults. */
            if ((signal >= 4 && signal <= 8) || signal == 11 || signal == 31) {
                print_color_string("Process ", VGA_RED);
                syscall_print_hex(sched_current_pid());
                print_color_string(" ended by signal ", VGA_RED);
                syscall_print_hex((unsigned int)signal);
                print_string(", EIP ");
                syscall_print_hex(regs->eip);
                print_char('\n');
            }
            syscall_signal_exit(128 + signal);
        }

        unsigned int user_stack = regs->useresp;
        if (user_stack < sizeof(syscall_signal_frame_t) + 15u ||
            !syscall_user_range_valid(regs, action.handler, 1u) ||
            !syscall_user_range_valid(regs, action.restorer, 1u)) {
            syscall_signal_exit(128 + 11);
        }
        unsigned int frame_address =
            (user_stack - (unsigned int)sizeof(syscall_signal_frame_t) - 15u) & ~15u;
        if (!syscall_user_range_valid(regs, frame_address,
                                      sizeof(syscall_signal_frame_t)) ||
            !paging_user_range_writable(frame_address,
                                        sizeof(syscall_signal_frame_t)))
            syscall_signal_exit(128 + 11);

        syscall_signal_frame_t* frame = (syscall_signal_frame_t*)frame_address;
        memset(frame, 0, sizeof(*frame));
        frame->restorer = action.restorer;
        frame->signal = signal;
        frame->info_address = frame_address +
            (unsigned int)offsetof(syscall_signal_frame_t, info);
        frame->context_address = frame_address +
            (unsigned int)offsetof(syscall_signal_frame_t, context);
        frame->info.signo = signal;
        frame->info.code = 0;
        syscall_signal_save_context(&frame->context, regs, old_mask);
        frame->context.mcontext.fpregs =
            frame_address + (unsigned int)offsetof(syscall_signal_frame_t, context) +
            (unsigned int)offsetof(syscall_ucontext_t, fpstate);
        frame->context.stack.flags = 2;

        regs->useresp = frame_address;
        regs->eip = action.handler;
        if (action.flags & 4) {
            ((unsigned int*)frame_address)[2] = frame->info_address;
            ((unsigned int*)frame_address)[3] = frame->context_address;
        }
        return;
    }
}

static int syscall_signal_return(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || regs->useresp < sizeof(syscall_signal_frame_t) - 4u)
        return -EFAULT;
    unsigned int frame_address = regs->useresp - 4u;
    if (!syscall_user_range_valid(regs, frame_address,
                                  sizeof(syscall_signal_frame_t)))
        return -EFAULT;
    syscall_signal_frame_t* frame = (syscall_signal_frame_t*)frame_address;
    syscall_ucontext_t* context = &frame->context;
    unsigned int* g = context->mcontext.gregs;
    unsigned int eip = g[14];
    unsigned int useresp = g[17];
    if (!syscall_user_range_valid(regs, eip, 1u) || useresp < 4u ||
        !paging_user_range_writable(useresp - 1u, 1u))
        return -EFAULT;

    regs->edi = g[4];
    regs->esi = g[5];
    regs->ebp = g[6];
    regs->ebx = g[8];
    regs->edx = g[9];
    regs->ecx = g[10];
    regs->eax = g[11];
    regs->eip = eip;
    regs->useresp = useresp;
    regs->cs = GDT_USER_CODE;
    regs->ss = GDT_USER_DATA;
    regs->ds = GDT_USER_DATA;
    regs->eflags = (g[16] & 0x00000CD5u) | 0x202u;
    sched_signal_restore_mask(context->sigmask);
    return 0;
}

void syscall_exit_if_killed(registers_t* regs) {
    if (!regs || (regs->cs & 3u) == 0 || !sched_get_current_vm_space()) return;
    int status = sched_current_kill_requested();
    if (status) syscall_exit_current_task(status);   /* 128 + the signal it stands in for */
    syscall_signal_deliver(regs);
}

void syscall_exit_faulted_task(registers_t* regs) {
    unsigned int cr2;
    __asm__ volatile("movl %%cr2, %0" : "=r"(cr2));
    print_color_string("Process ", VGA_RED);
    syscall_print_hex(sched_current_pid());
    print_color_string(" stopped after CPU exception: vector ", VGA_RED);
    syscall_print_hex(regs->int_no);
    print_string(", EIP ");
    syscall_print_hex(regs->eip);
    if (regs->int_no == 14u) {
        print_string(", CR2 ");
        syscall_print_hex(cr2);
    }
    print_char('\n');
    syscall_exit_current_task(128 + (int)regs->int_no);
}

void syscall_signal_call(registers_t* regs, unsigned int num,
                         unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    switch (num) {
        case SYS_SIGACTION: {
            if (arg1 == 0 || arg1 >= 32u || arg1 == 9u || arg1 == 19u) {
                regs->eax = (unsigned int)-EINVAL;
                break;
            }
            sched_signal_action_t new_action;
            sched_signal_action_t old_action;
            sched_signal_action_t* new_action_ptr = (sched_signal_action_t*)0;
            syscall_sigaction_t user_action;
            if (arg2) {
                memcpy(&user_action, (const void*)arg2, sizeof(user_action));
                new_action.handler = user_action.handler;
                new_action.mask = user_action.mask;
                new_action.flags = (unsigned int)user_action.flags;
                new_action.restorer = user_action.restorer;
                if (new_action.handler != 0u && new_action.handler != 1u &&
                    (!new_action.restorer ||
                     !syscall_user_range_valid(regs, new_action.handler, 1u) ||
                     !syscall_user_range_valid(regs, new_action.restorer, 1u))) {
                    regs->eax = (unsigned int)-EINVAL;
                    break;
                }
                new_action_ptr = &new_action;
            }
            int result = sched_signal_action((int)arg1, new_action_ptr,
                                             arg3 ? &old_action : (sched_signal_action_t*)0);
            if (result == 0 && arg3) {
                syscall_sigaction_t output = {
                    old_action.handler, old_action.mask, (int)old_action.flags,
                    old_action.restorer
                };
                memcpy((void*)arg3, &output, sizeof(output));
            }
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_SIGPROCMASK: {
            unsigned int set = 0;
            unsigned int old_set = 0;
            if (arg2) memcpy(&set, (const void*)arg2, sizeof(set));
            int result = sched_signal_mask(arg2 ? (int)arg1 : -1, set,
                                           arg3 ? &old_set : (unsigned int*)0);
            if (result == 0 && arg3) memcpy((void*)arg3, &old_set, sizeof(old_set));
            regs->eax = (unsigned int)result;
            break;
        }

        case SYS_SIGPENDING: {
            unsigned int pending = sched_signal_pending();
            memcpy((void*)arg1, &pending, sizeof(pending));
            regs->eax = 0;
            break;
        }

        case SYS_SIGSUSPEND: {
            unsigned int mask;
            unsigned int old_mask;
            memcpy(&mask, (const void*)arg1, sizeof(mask));
            regs->eax = (unsigned int)sched_signal_suspend(mask, &old_mask);
            break;
        }

        case SYS_SIGRETURN: {
            int result = syscall_signal_return(regs);
            if (result < 0) regs->eax = (unsigned int)result;
            break;
        }

        case SYS_TKILL:
            if (arg2 == 19u)
                regs->eax = (unsigned int)-ENOSYS;
            else if (arg1 == usercmd_current_pid() &&
                     sched_get_current_vm_space())
                regs->eax = (unsigned int)sched_signal_send(
                    1u, (int)arg2, 1);
            else
                regs->eax = (unsigned int)sched_signal_send(
                    arg1, (int)arg2, 1);
            break;

        case SYS_KILL:
            if (arg2 == 19u)
                regs->eax = (unsigned int)-ENOSYS;
            else if (arg1 == usercmd_current_pid() &&
                     sched_current_pid() <= 1u && sched_get_current_vm_space())
                regs->eax = (unsigned int)sched_signal_send(
                    sched_current_tid(), (int)arg2, 1);
            else
                regs->eax = (unsigned int)sched_signal_send(
                    arg1, (int)arg2, 0);
            break;
    }
}
