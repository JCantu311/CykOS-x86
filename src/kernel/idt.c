#include "random.h"
#include "idt.h"
#include "cykastd.h"
#include "usercmd.h"
#include "sched.h"
#include "syscall.h"
#include "input.h"

#define IDT_ENTRIES 256

static idt_entry_t g_idt[IDT_ENTRIES];
static idt_ptr_t   g_idtp;
static isr_handler_t g_interrupt_handlers[IDT_ENTRIES];
static volatile unsigned int g_pit_ticks;
static int g_idt_ready;

int idt_is_ready(void) {
    return g_idt_ready;
}

unsigned int idt_get_millis(void) {
    /* PIT is configured for 1 kHz, so each interrupt represents 1 ms. */
    return g_pit_ticks;
}

#define KEYBOARD_QUEUE_SIZE 256
#define KEYBOARD_QUEUE_MASK (KEYBOARD_QUEUE_SIZE - 1)
static volatile unsigned char g_keyboard_queue[KEYBOARD_QUEUE_SIZE];
static volatile unsigned char g_keyboard_head;
static volatile unsigned char g_keyboard_tail;
static volatile unsigned char g_irq_ctrl_down;
static volatile unsigned char g_irq_alt_down;
/* When set, Ctrl+C typed while a program runs aborts it from the IRQ handler.
 * The terminal clears it while a program has turned off ISIG (raw mode), so
 * the program receives Ctrl+C as an ordinary 0x03 byte. */
static volatile unsigned char g_irq_interrupt_key = 1;

void keyboard_irq_set_interrupt_key(int enabled) {
    g_irq_interrupt_key = enabled ? 1u : 0u;
}

int keyboard_irq_has_scancode(void) {
    return g_keyboard_head != g_keyboard_tail;
}

int keyboard_irq_read_scancode(void) {
    unsigned char tail = g_keyboard_tail;
    if (tail == g_keyboard_head) return -1;
    unsigned char scancode = g_keyboard_queue[tail];
    g_keyboard_tail = (unsigned char)((tail + 1) & KEYBOARD_QUEUE_MASK);
    return scancode;
}

static void keyboard_queue_clear(void) {
    g_keyboard_tail = g_keyboard_head;
}

void keyboard_irq_reset_state(void) {
    keyboard_queue_clear();
    g_irq_ctrl_down = 0;
    g_irq_alt_down = 0;
}

static void keyboard_queue_push(unsigned char scancode) {
    unsigned char head = g_keyboard_head;
    unsigned char next = (unsigned char)((head + 1) & KEYBOARD_QUEUE_MASK);
    if (next == g_keyboard_tail) {
        g_keyboard_tail = (unsigned char)((g_keyboard_tail + 1) & KEYBOARD_QUEUE_MASK);
    }
    g_keyboard_queue[head] = scancode;
    g_keyboard_head = next;
}

void keyboard_irq_inject_scancode(unsigned char scancode) {
    /* USB keyboards and the mouse driver's controller reads come here. */
    if (input_irq_grabbed()) input_irq_push_scancode(scancode);
    else keyboard_queue_push(scancode);
}

#define MOUSE_QUEUE_SIZE 256
static volatile unsigned char g_mouse_queue[MOUSE_QUEUE_SIZE];
static volatile unsigned char g_mouse_head;
static volatile unsigned char g_mouse_tail;

int mouse_irq_read_byte(void) {
    unsigned char tail = g_mouse_tail;
    if (tail == g_mouse_head) return -1;
    unsigned char value = g_mouse_queue[tail];
    g_mouse_tail = (unsigned char)(tail + 1);
    return value;
}

void mouse_irq_inject_byte(unsigned char value) {
    unsigned char head = g_mouse_head;
    unsigned char next = (unsigned char)(head + 1);
    if (next == g_mouse_tail) g_mouse_tail = (unsigned char)(g_mouse_tail + 1);  /* drop oldest */
    g_mouse_queue[head] = value;
    g_mouse_head = next;
}

static void mouse_irq_handler(registers_t* regs) {
    (void)regs;
    /* Only take the byte if the controller really has mouse (AUX) data. */
    if ((inb(0x64) & 0x21) == 0x21) {
        unsigned char value = inb(0x60);
        mouse_irq_inject_byte(value);
        random_add_timing(0x100u | value);
    }
    outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

/* Stops the foreground program from the keyboard IRQ (Ctrl+C, or
 * Ctrl+Alt+Backspace while input is grabbed). */
static void keyboard_irq_abort_foreground(registers_t* regs) {
    keyboard_queue_clear();
    if ((regs->cs & 3u) != 0 && usercmd_redirect_user_irq(regs)) {
        /* Return to a user-mapped exit trampoline, then terminate by syscall. */
    } else if (!usercmd_is_app_started()) {
        /* The loader is still executing on the kernel stack. Let it unwind
         * normally instead of replacing EIP inside a kernel C call. */
        usercmd_request_cancel();
    } else {
        /* Let kernel syscall frames unwind before redirecting to user mode. */
        usercmd_request_app_abort();
        /* A blocking SYS_GET_KEY/SYS_READ may be the kernel frame that
         * was interrupted. Feed it ETX so it can unwind immediately. */
        keyboard_queue_push(0x1D); /* Ctrl make */
        keyboard_queue_push(0x2E); /* C make -> ETX in the keyboard driver */
    }
}

static void keyboard_irq_handler(registers_t* regs) {
    unsigned char scancode = inb(0x60);
    random_add_timing(scancode);   /* key timing feeds the random generator */
    if (scancode == 0x1D) g_irq_ctrl_down = 1;
    else if (scancode == 0x9D) g_irq_ctrl_down = 0;
    else if (scancode == 0x38) g_irq_alt_down = 1;    /* either Alt (E0 38 is AltGr) */
    else if (scancode == 0xB8) g_irq_alt_down = 0;

    if (input_irq_grabbed()) {
        /* A display server owns the keyboard; Ctrl+C is an ordinary key.
         * Ctrl+Alt+Backspace takes the keyboard and screen back. */
        if (g_irq_ctrl_down && g_irq_alt_down && scancode == 0x0E) {
            input_irq_emergency_release();
            if ((regs->cs & 3u) != 0 && input_take_restore_request()) {
                /* User code was interrupted, so no system call is half done
                 * (they are only switched out at sleep points): give the
                 * console back now, even if the program never makes
                 * another system call. Otherwise the next one does it. */
                syscall_restore_console();
                syscall_flush_deferred_console();
            }
            if (usercmd_is_running()) keyboard_irq_abort_foreground(regs);
        } else {
            input_irq_push_scancode(scancode);
        }
    } else if (g_irq_interrupt_key && g_irq_ctrl_down && scancode == 0x2E && usercmd_is_running()) {
        keyboard_irq_abort_foreground(regs);
    } else {
        keyboard_queue_push(scancode);
    }
    outb(0x20, 0x20);
}

static void pit_irq_handler(registers_t* regs) {
    (void)regs;
    g_pit_ticks++;
    outb(0x20, 0x20);
    syscall_exit_if_killed(regs);   /* a task stopped by Ctrl+Alt+Backspace */
    sched_tick_from_irq();
}

static void pic_init(void) {
    outb(0x20, 0x11); outb(0x80, 0);
    outb(0xA0, 0x11); outb(0x80, 0);
    outb(0x21, 0x20); outb(0x80, 0);
    outb(0xA1, 0x28); outb(0x80, 0);
    outb(0x21, 0x04); outb(0x80, 0);
    outb(0xA1, 0x02); outb(0x80, 0);
    outb(0x21, 0x01); outb(0x80, 0);
    outb(0xA1, 0x01); outb(0x80, 0);
    // Enable PIT IRQ0 and keyboard IRQ1.
    outb(0x21, 0xF8);   /* IRQ0 timer, IRQ1 keyboard, IRQ2 cascade */
    outb(0xA1, 0xEF);   /* IRQ12 PS/2 mouse */
}

// Names of standard x86 CPU exceptions (0..31)
static const char* const g_exception_messages[32] = {
    "Division by Zero",
    "Debug",
    "Non-Maskable Interrupt",
    "Breakpoint",
    "Into Detected Overflow",
    "Out of Bounds",
    "Invalid Opcode",
    "No Coprocessor",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Bad TSS",
    "Segment Not Present",
    "Stack Fault",
    "General Protection Fault",
    "Page Fault",
    "Unknown Interrupt",
    "Coprocessor Fault",
    "Alignment Check",
    "Machine Check",
    "SIMD Floating-Point Exception",
    "Virtualization Exception",
    "Control Protection Exception",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved"
};

void idt_set_gate(unsigned char num, unsigned int base, unsigned short sel, unsigned char flags) {
    g_idt[num].offset_low  = (base & 0xFFFF);
    g_idt[num].offset_high = (base >> 16) & 0xFFFF;
    g_idt[num].selector    = sel;
    g_idt[num].zero        = 0;
    g_idt[num].type_attr   = flags;
}

void register_interrupt_handler(unsigned char n, isr_handler_t handler) {
    g_interrupt_handlers[n] = handler;
}

/* Enables a legacy PIC line (0-15); register its handler first. */
void idt_unmask_irq(unsigned int irq) {
    if (irq >= 16) return;
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    if (irq < 8) {
        outb(0x21, (unsigned char)(inb(0x21) & ~(1u << irq)));
    } else {
        outb(0xA1, (unsigned char)(inb(0xA1) & ~(1u << (irq - 8))));
        outb(0x21, (unsigned char)(inb(0x21) & ~(1u << 2)));   /* cascade */
    }
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}

// Print 32-bit hex value to VGA screen
static void print_hex32(unsigned int n) {
    const char hex[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 7; i >= 0; i--) {
        buf[2 + (7 - i)] = hex[(n >> (i * 4)) & 0x0F];
    }
    buf[10] = '\0';
    print_string(buf);
}

// Common exception dispatcher called by all CPU exception ISRs
void fault_handler(registers_t* regs) {
    // If a custom handler is registered (e.g. syscall 0x80), invoke it
    if (g_interrupt_handlers[regs->int_no] != (void*)0) {
        g_interrupt_handlers[regs->int_no](regs);
        return;
    }

    // A forked user task that faults ends alone; the foreground app's abort
    // path below runs on that app's stack and must not be entered from
    // another task.
    if ((regs->cs & 3u) != 0 && sched_current_pid() > 1u) {
        syscall_exit_faulted_task(regs);
    }

    // Recover from faults in a loaded app instead of disabling all interrupts
    // and trapping the machine on the kernel panic screen.
    if (usercmd_is_app_started()) {
        usercmd_abort_from_exception(regs->int_no, regs->eip, regs->err_code,
                                     regs);
    }

    // Unhandled CPU Exception: Display Blue Screen / Crash Dump
    syscall_restore_console();   /* the panic must be visible */
    clear_screen();
    print_color_string("================================================================================\n", VGA_RED);
    print_color_string("                    CYKOS KERNEL PANIC: UNHANDLED EXCEPTION                     \n", VGA_RED);
    print_color_string("================================================================================\n\n", VGA_RED);

    print_color_string(" Exception: ", VGA_WHITE);
    if (regs->int_no < 32) {
        print_color_string(g_exception_messages[regs->int_no], VGA_RED);
    } else {
        print_color_string("Unknown Vector", VGA_RED);
    }
    print_string(" (Interrupt ");
    print_hex32(regs->int_no);
    print_string(")\n");

    print_string(" Error Code: ");
    print_hex32(regs->err_code);
    print_string("\n\n");

    print_color_string(" CPU Registers:\n", VGA_GREEN);
    print_string("  EIP: "); print_hex32(regs->eip);
    print_string("  CS:  "); print_hex32(regs->cs);
    print_string("  EFLAGS: "); print_hex32(regs->eflags);
    print_string("\n");

    print_string("  EAX: "); print_hex32(regs->eax);
    print_string("  EBX: "); print_hex32(regs->ebx);
    print_string("  ECX:    "); print_hex32(regs->ecx);
    print_string("  EDX:    "); print_hex32(regs->edx);
    print_string("\n");

    print_string("  ESI: "); print_hex32(regs->esi);
    print_string("  EDI: "); print_hex32(regs->edi);
    print_string("  EBP:    "); print_hex32(regs->ebp);
    print_string("  ESP:    "); print_hex32(regs->useresp);
    print_string("\n\n");

    print_color_string("System halted to prevent memory corruption. Please reboot your computer.\n", VGA_WHITE);

    // Halt the CPU indefinitely
    while (1) {
        asm volatile("cli; hlt");
    }
}

// Low-level assembly ISR stubs generated via GNU Assembler macros
extern void isr0(void);  extern void isr1(void);  extern void isr2(void);  extern void isr3(void);
extern void isr4(void);  extern void isr5(void);  extern void isr6(void);  extern void isr7(void);
extern void isr8(void);  extern void isr9(void);  extern void isr10(void); extern void isr11(void);
extern void isr12(void); extern void isr13(void); extern void isr14(void); extern void isr15(void);
extern void isr16(void); extern void isr17(void); extern void isr18(void); extern void isr19(void);
extern void isr20(void); extern void isr21(void); extern void isr22(void); extern void isr23(void);
extern void isr24(void); extern void isr25(void); extern void isr26(void); extern void isr27(void);
extern void isr28(void); extern void isr29(void); extern void isr30(void); extern void isr31(void);
extern void isr32(void);  // IRQ0: PIT timer
extern void isr33(void);  // IRQ1: keyboard
extern void isr44(void);  // IRQ12: PS/2 mouse
extern void isr46(void);  // IRQ14: primary IDE
extern void isr47(void);  // IRQ15: secondary IDE
extern void isr128(void); // Vector 0x80: Syscall Gate

// Inline assembly defining the raw ISR stubs
__asm__(
    ".text\n"
    ".align 4\n"

    // Macro for exceptions without CPU error code (pushes dummy 0)
    ".macro ISR_NOERRCODE num\n"
    ".global isr\\num\n"
    "isr\\num:\n"
    "    pushl $0\n"          // Dummy error code
    "    pushl $\\num\n"       // Interrupt number
    "    jmp isr_common_stub\n"
    ".endm\n"

    // Macro for exceptions WITH CPU error code (error code already pushed by CPU)
    ".macro ISR_ERRCODE num\n"
    ".global isr\\num\n"
    "isr\\num:\n"
    "    pushl $\\num\n"       // Interrupt number
    "    jmp isr_common_stub\n"
    ".endm\n"

    // Generate ISRs 0..31
    "ISR_NOERRCODE 0\n"
    "ISR_NOERRCODE 1\n"
    "ISR_NOERRCODE 2\n"
    "ISR_NOERRCODE 3\n"
    "ISR_NOERRCODE 4\n"
    "ISR_NOERRCODE 5\n"
    "ISR_NOERRCODE 6\n"
    "ISR_NOERRCODE 7\n"
    "ISR_ERRCODE   8\n"   // Double Fault
    "ISR_NOERRCODE 9\n"
    "ISR_ERRCODE   10\n"  // Invalid TSS
    "ISR_ERRCODE   11\n"  // Segment Not Present
    "ISR_ERRCODE   12\n"  // Stack Fault
    "ISR_ERRCODE   13\n"  // General Protection Fault
    "ISR_ERRCODE   14\n"  // Page Fault
    "ISR_NOERRCODE 15\n"
    "ISR_NOERRCODE 16\n"
    "ISR_ERRCODE   17\n"  // Alignment Check
    "ISR_NOERRCODE 18\n"
    "ISR_NOERRCODE 19\n"
    "ISR_NOERRCODE 20\n"
    "ISR_NOERRCODE 21\n"
    "ISR_NOERRCODE 22\n"
    "ISR_NOERRCODE 23\n"
    "ISR_NOERRCODE 24\n"
    "ISR_NOERRCODE 25\n"
    "ISR_NOERRCODE 26\n"
    "ISR_NOERRCODE 27\n"
    "ISR_NOERRCODE 28\n"
    "ISR_NOERRCODE 29\n"
    "ISR_NOERRCODE 30\n"
    "ISR_NOERRCODE 31\n"

    // Remapped master PIC IRQ0 (PIT timer) and IRQ1 (keyboard)
    "ISR_NOERRCODE 32\n"
    "ISR_NOERRCODE 33\n"
    "ISR_NOERRCODE 44\n"   // IRQ12: PS/2 mouse
    "ISR_NOERRCODE 46\n"   // IRQ14: primary IDE
    "ISR_NOERRCODE 47\n"   // IRQ15: secondary IDE

    // Syscall 0x80 (128)
    "ISR_NOERRCODE 128\n"

    // Common landing stub: saves full CPU state, sets kernel segments, calls C dispatcher
    "isr_common_stub:\n"
    "    cld\n"               // C code assumes DF=0; user mode may have set it (iret restores it).
    "    pusha\n"
    "    movw %ds, %ax\n"
    "    pushl %eax\n"
    "    movw %fs, %ax\n"
    "    pushl %eax\n"
    "    movw %gs, %ax\n"
    "    pushl %eax\n"
    "    movw $0x10, %ax\n"   // Load Kernel Data Segment (0x10)
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    movw %ax, %fs\n"
    "    movw %ax, %gs\n"
    "    pushl %esp\n"        // Pass segment selectors and CPU state to C.
    "    call fault_handler\n"
    "    addl $4, %esp\n"     // popa below reloads the (possibly updated) registers_t.eax.
    "    popl %eax\n"
    "    movw %ax, %gs\n"
    "    popl %eax\n"
    "    movw %ax, %fs\n"
    "    popl %eax\n"
    "    movw %ax, %ds\n"
    "    movw %ax, %es\n"
    "    popa\n"
    "    addl $8, %esp\n"     // Clean up pushed error code and interrupt number
    "    iret\n"
);

void idt_init(void) {
    g_idtp.limit = (sizeof(idt_entry_t) * IDT_ENTRIES) - 1;
    g_idtp.base  = (unsigned int)&g_idt;

    memset(&g_idt, 0, sizeof(g_idt));
    memset(&g_interrupt_handlers, 0, sizeof(g_interrupt_handlers));
    g_pit_ticks = 0;

    // Install CPU Exception Handlers (0..31) - Ring 0 interrupt gates (0x8E)
    idt_set_gate(0,  (unsigned int)isr0,  0x08, 0x8E);
    idt_set_gate(1,  (unsigned int)isr1,  0x08, 0x8E);
    idt_set_gate(2,  (unsigned int)isr2,  0x08, 0x8E);
    idt_set_gate(3,  (unsigned int)isr3,  0x08, 0x8E);
    idt_set_gate(4,  (unsigned int)isr4,  0x08, 0x8E);
    idt_set_gate(5,  (unsigned int)isr5,  0x08, 0x8E);
    idt_set_gate(6,  (unsigned int)isr6,  0x08, 0x8E);
    idt_set_gate(7,  (unsigned int)isr7,  0x08, 0x8E);
    idt_set_gate(8,  (unsigned int)isr8,  0x08, 0x8E);
    idt_set_gate(9,  (unsigned int)isr9,  0x08, 0x8E);
    idt_set_gate(10, (unsigned int)isr10, 0x08, 0x8E);
    idt_set_gate(11, (unsigned int)isr11, 0x08, 0x8E);
    idt_set_gate(12, (unsigned int)isr12, 0x08, 0x8E);
    idt_set_gate(13, (unsigned int)isr13, 0x08, 0x8E);
    idt_set_gate(14, (unsigned int)isr14, 0x08, 0x8E);
    idt_set_gate(15, (unsigned int)isr15, 0x08, 0x8E);
    idt_set_gate(16, (unsigned int)isr16, 0x08, 0x8E);
    idt_set_gate(17, (unsigned int)isr17, 0x08, 0x8E);
    idt_set_gate(18, (unsigned int)isr18, 0x08, 0x8E);
    idt_set_gate(19, (unsigned int)isr19, 0x08, 0x8E);
    idt_set_gate(20, (unsigned int)isr20, 0x08, 0x8E);
    idt_set_gate(21, (unsigned int)isr21, 0x08, 0x8E);
    idt_set_gate(22, (unsigned int)isr22, 0x08, 0x8E);
    idt_set_gate(23, (unsigned int)isr23, 0x08, 0x8E);
    idt_set_gate(24, (unsigned int)isr24, 0x08, 0x8E);
    idt_set_gate(25, (unsigned int)isr25, 0x08, 0x8E);
    idt_set_gate(26, (unsigned int)isr26, 0x08, 0x8E);
    idt_set_gate(27, (unsigned int)isr27, 0x08, 0x8E);
    idt_set_gate(28, (unsigned int)isr28, 0x08, 0x8E);
    idt_set_gate(29, (unsigned int)isr29, 0x08, 0x8E);
    idt_set_gate(30, (unsigned int)isr30, 0x08, 0x8E);
    idt_set_gate(31, (unsigned int)isr31, 0x08, 0x8E);

    idt_set_gate(32, (unsigned int)isr32, 0x08, 0x8E);
    register_interrupt_handler(32, pit_irq_handler);
    idt_set_gate(33, (unsigned int)isr33, 0x08, 0x8E);
    register_interrupt_handler(33, keyboard_irq_handler);
    idt_set_gate(44, (unsigned int)isr44, 0x08, 0x8E);
    idt_set_gate(46, (unsigned int)isr46, 0x08, 0x8E);
    idt_set_gate(47, (unsigned int)isr47, 0x08, 0x8E);
    register_interrupt_handler(44, mouse_irq_handler);

    // Install Syscall Handler at 0x80 (128) - 0xEE sets DPL=3 so userland can call 'int 0x80'
    idt_set_gate(128, (unsigned int)isr128, 0x08, 0xEE);

    // Load IDT into CPU register
    asm volatile("lidt %0" : : "m"(g_idtp));
    g_idt_ready = 1;
    pic_init();
    /* PIT channel 0 at 1 kHz; channel 2 remains available for PC speaker. */
    outb(0x43, 0x36);
    outb(0x40, 1193 & 0xFF);
    outb(0x40, (1193 >> 8) & 0xFF);
    asm volatile("sti");
}
