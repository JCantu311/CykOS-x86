/* Shutting down and restarting: the reboot system call and the shell's
 * shutdown and reboot commands both end here.
 *
 * Every other user program is asked to end (as Ctrl+Alt+Backspace does)
 * and given a moment to close its files; then the filesystems are written
 * out and the machine is powered off through ACPI (with the QEMU, Bochs
 * and APM ports as fallbacks) or reset through the ACPI reset register,
 * the keyboard controller and, failing both, a triple fault. */
#include "power.h"

#include "acpi.h"
#include "cykastd.h"
#include "sched.h"
#include "vfs.h"

#define PROGRAMS_EXIT_MS 2000

static void triple_fault(void) {
    struct __attribute__((packed)) {
        unsigned short limit;
        unsigned int base;
    } empty = { 0, 0 };
    __asm__ volatile("lidt %0; int3" : : "m"(empty));
}

void system_power(int how) {
    print_string(how == POWER_RESTART ? "\nRestarting CykOS...\n" : "\nShutting down CykOS...\n");

    /* The other programs end; the caller (a program, or the kernel's shell)
     * is spared, as it never returns from here. */
    unsigned int self = sched_current_pid();
    sched_kill_user_tasks_except(self);
    for (int waited = 0; waited < PROGRAMS_EXIT_MS && sched_user_tasks_alive(self); waited += 20) sched_sleep_ms(20);

    vfs_sync();
    __asm__ volatile("cli");

    if (how == POWER_RESTART) {
        acpi_reset();
        /* The keyboard controller's reset line, once its input buffer is empty. */
        for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {
        }
        outb(0x64, 0xFE);
        msecwait(500);
        triple_fault();
    } else {
        acpi_power_off();
        outw(0x604, 0x2000);  /* QEMU */
        outw(0xB004, 0x2000); /* Bochs, older QEMU */
        outw(0x4004, 0x3400); /* VirtualBox APM */
        msecwait(500);
    }
    print_string("It is now safe to turn off your computer.\n");
    for (;;) __asm__ volatile("cli; hlt");
}
