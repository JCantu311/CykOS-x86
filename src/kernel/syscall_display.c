/* Graphics system calls: display modes, drawing through the display driver
 * (pixels, rectangles, bitmaps, the palette), mode information, and handing
 * the linear framebuffer to one display server at a time. */

#include "syscall.h"
#include "cykastd.h"
#include "modload.h"
#include "usercmd.h"
#include "paging.h"
#include "sched.h"
#include "input.h"
#include "terminal.h"
#include <stddef.h>

#include "syscall_internal.h"

/* ---- Display ownership --------------------------------------------------
 * One process at a time may map the linear framebuffer (SYS_GFX_MAP): a
 * display server. While it holds the screen, other processes cannot change
 * the mode or draw through the display syscalls, and when it ends - exit,
 * Ctrl+C, fault, or a task that disappears - the screen returns to text. */
#define DISPLAY_MAP_MAX 0x2000000u   /* map at most 32 MiB of video memory */
static unsigned int g_display_owner;            /* PID, 0 when nobody holds the screen */
static int g_display_owner_is_task;             /* owner is a scheduler task (fork child) */
static paging_space_t* g_display_map_space;     /* address space holding the mapping */
static unsigned int g_display_map_address;
static unsigned int g_display_map_size;
static unsigned int g_display_map_physical;

/* Ends ownership. The mapping is removed from every address space that has
 * it - the owner and its forked children - so nothing can write to video
 * memory once the text console (or the next owner) uses it again. */
static void syscall_display_release(void) {
    if (g_display_map_size) paging_revoke_device(g_display_map_physical, g_display_map_size);
    g_display_map_physical = 0;
    g_display_owner = 0;
    g_display_owner_is_task = 0;
    g_display_map_space = (void*)0;
    g_display_map_address = 0;
    g_display_map_size = 0;
}

static paging_space_t* syscall_current_space(void) {
    paging_space_t* space = sched_get_current_vm_space();
    return space ? space : paging_get_active_address_space();
}

/* Gives the screen and the keyboard back to the text console. */
void syscall_restore_console(void) {
    input_release_grab();
    syscall_display_release();
    console_set_suspended(0);   /* the mode switch below clears the screen */
    cyk_display_driver_t* dpy = modload_get_display_driver();
    if (dpy && dpy->get_mode && dpy->get_mode() != 0) dpy->set_mode(0);
    console_text_changed();
}

/* True when another, still running process holds the screen. */
static int syscall_display_busy(void) {
    if (!g_display_owner || g_display_owner == usercmd_current_pid()) return 0;
    if (g_display_owner_is_task && !sched_pid_alive(g_display_owner)) {
        syscall_restore_console();   /* the owner vanished without cleanup */
        return 0;
    }
    return 1;
}

void syscall_display_process_exited(unsigned int pid) {
    if (pid && pid == g_display_owner) {
        syscall_restore_console();
        syscall_flush_deferred_console();
    }
}

static int syscall_display_map(registers_t* regs, unsigned int* size_out) {
    cyk_display_driver_t* dpy = modload_get_display_driver();
    if ((regs->cs & 3u) == 0) return -EPERM;   /* ring 0 uses SYS_GFX_FRAMEBUF */
    if (!dpy || !dpy->get_linear_framebuffer) return -ENODEV;
    if (syscall_display_busy()) return -EBUSY;
    unsigned int physical, size;
    if (dpy->get_linear_framebuffer(&physical, &size) != 0) return -EINVAL;   /* no linear mode */
    if (size > DISPLAY_MAP_MAX) size = DISPLAY_MAP_MAX;
    unsigned int pid = usercmd_current_pid();
    paging_space_t* space = syscall_current_space();
    unsigned int address;
    if (g_display_owner == pid && g_display_map_address && g_display_map_space == space) {
        address = g_display_map_address;   /* already mapped */
        size = g_display_map_size;
    } else {
        if (g_display_owner == pid && g_display_map_size)
            paging_revoke_device(g_display_map_physical, g_display_map_size);   /* stale copies */
        address = usercmd_map_device(physical, size);
        if (!address) return -ENOMEM;
    }
    g_display_map_physical = physical;
    g_display_owner = pid;
    g_display_owner_is_task = sched_current_pid() > 1u;
    g_display_map_space = space;
    g_display_map_address = address;
    g_display_map_size = size;
    console_set_suspended(1);
    if (size_out) *size_out = size;
    return (int)address;
}

static int syscall_display_unmap(void) {
    if (!g_display_owner || g_display_owner != usercmd_current_pid()) return -EINVAL;
    syscall_display_release();
    return 0;
}

/* After execve: the old image and its framebuffer mapping are gone; a
 * new program of the owner keeps the screen and maps it again. */
void syscall_display_exec(unsigned int pid) {
    if (g_display_owner != pid) return;
    g_display_map_space = (void*)0;
    g_display_map_address = 0;
}

int syscall_graphics_mode_active(void) {
    cyk_display_driver_t* dpy = modload_get_display_driver();
    return dpy && dpy->get_mode && dpy->get_mode() != 0;
}

void syscall_display_call(registers_t* regs, unsigned int num,
                          unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    (void)arg1, (void)arg2, (void)arg3;
    /* The screen belongs to the display server: other processes may only
     * ask for mode information, map it when it is free, or go back to text
     * (SYS_GFX_MODE -1). */
    switch (num) {
        case SYS_GFX_MODE: case SYS_GFX_PUTPIXEL: case SYS_GFX_RECT: case SYS_GFX_CLEAR:
        case SYS_GFX_BITMAP: case SYS_GFX_PALETTE: case SYS_GFX_FRAMEBUF:
            if ((num != SYS_GFX_MODE || (int)arg1 != -1) && syscall_display_busy()) {
                regs->eax = (unsigned int)-EBUSY;
                return;
            }
            break;
        default:
            break;
    }

    switch (num) {
        case SYS_GFX_MODE: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (!dpy) {
                regs->eax = (unsigned int)-1;
            } else if ((int)arg1 == -1) {
                regs->eax = (unsigned int)dpy->get_mode();
            } else {
                if ((int)arg1 == 0) console_set_suspended(0);   /* set_mode clears the text screen */
                regs->eax = (unsigned int)dpy->set_mode((int)arg1);
                console_set_suspended(dpy->get_mode() != 0);
                console_text_changed();   /* the mode switch rewrote video memory */
                if ((int)arg1 == 0 && (int)regs->eax == 0)
                    syscall_flush_deferred_console();
            }
            break;
        }

        case SYS_GFX_PUTPIXEL: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->put_pixel) {
                dpy->put_pixel((int)arg1, (int)arg2, (unsigned char)arg3);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_RECT: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->fill_rect) {
                int x = (int)((short)(arg1 >> 16));
                int y = (int)((short)(arg1 & 0xFFFF));
                int w = (int)((short)(arg2 >> 16));
                int h = (int)((short)(arg2 & 0xFFFF));
                dpy->fill_rect(x, y, w, h, (unsigned char)arg3);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_CLEAR: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->clear) {
                dpy->clear((unsigned char)arg1);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_FRAMEBUF: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if ((regs->cs & 3u) != 0) {
                /* Never hand a kernel-mapped device address to user code. */
                regs->eax = 0;
            } else if (dpy && dpy->get_framebuffer) {
                regs->eax = (unsigned int)dpy->get_framebuffer();
                console_text_changed();   /* ring-0 caller may write VRAM directly */
                g_framebuffer_handed_out = 1;
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_GFX_INFO: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->get_info && arg1) {
                regs->eax = (unsigned int)dpy->get_info((cyk_display_info_t*)arg1);
                if ((regs->cs & 3u) != 0) {
                    /* User code sees only its own mapping (SYS_GFX_MAP): the
                     * picture may start inside it (a mode centred in the
                     * firmware framebuffer). */
                    int mine = g_display_owner && g_display_owner == usercmd_current_pid() &&
                               g_display_map_space == syscall_current_space();
                    unsigned int offset = (unsigned int)((cyk_display_info_t*)arg1)->framebuffer -
                                          g_display_map_physical;
                    if (!mine || offset >= g_display_map_size) offset = 0;
                    ((cyk_display_info_t*)arg1)->framebuffer =
                        (unsigned char*)(mine ? g_display_map_address + offset : 0u);
                }
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_MAP:
            regs->eax = (unsigned int)syscall_display_map(regs, (unsigned int*)arg1);
            break;

        case SYS_GFX_UNMAP:
            regs->eax = (unsigned int)syscall_display_unmap();
            break;

        case SYS_GFX_BITMAP: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            if (dpy && dpy->draw_bitmap_ex && arg2) {
                int x = (int)(short)(arg1 >> 16);
                int y = (int)(short)(arg1 & 0xFFFF);
                regs->eax = (unsigned int)dpy->draw_bitmap_ex(x, y, (const cyk_bitmap_t*)arg2);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_GFX_PALETTE: {
            cyk_display_driver_t* dpy = modload_get_display_driver();
            unsigned int first = arg1 >> 16;
            unsigned int count = arg1 & 0xFFFF;
            if (dpy && dpy->set_palette && arg2 && count) {
                regs->eax = (unsigned int)dpy->set_palette(
                    first, count, (const unsigned char*)arg2);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }
    }
}
