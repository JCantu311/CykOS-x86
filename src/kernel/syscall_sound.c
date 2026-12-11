/* Sound system calls: tones, the chime, samples and streams through the
 * loaded sound drivers, with a PC speaker fallback in the kernel for tones,
 * the chime and stop. */

#include "syscall.h"
#include "cykastd.h"
#include "modload.h"
#include <stddef.h>

#include "syscall_internal.h"

/* Sound drivers that provide streaming / continuous tones, if any. */
static cyk_sound_driver_t* g_stream_driver; /* driver with an open stream */

static cyk_sound_driver_t* syscall_find_sound_driver(int cap) {
    cyk_sound_driver_t* drivers[8];
    int count = modload_get_all_sound_drivers(drivers, 8);
    for (int i = 0; i < count; i++) {
        cyk_sound_driver_t* d = drivers[i];
        if (!d || !d->get_caps || !(d->get_caps() & cap)) continue;
        if (cap == SOUND_CAP_STREAM && (!d->stream_open || !d->stream_write ||
                                        !d->stream_queued || !d->stream_close)) continue;
        if (cap == SOUND_CAP_SPEAKER && !d->tone_set) continue;
        return d;
    }
    return (cyk_sound_driver_t*)0;
}

/* Silences audio a program left running. Called before and after programs. */
void syscall_sound_program_reset(void) {
    if (g_stream_driver) {
        g_stream_driver->stream_close();
        g_stream_driver = (cyk_sound_driver_t*)0;
    }
    cyk_sound_driver_t* speaker = syscall_find_sound_driver(SOUND_CAP_SPEAKER);
    if (speaker) speaker->tone_set(0);
}

void syscall_sound_call(registers_t* regs, unsigned int num,
                        unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    (void)arg1, (void)arg2, (void)arg3;
    switch (num) {
        case SYS_SOUND_TONE: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->tone) {
                snd->tone(arg1, arg2);
                regs->eax = 0;
            } else if (arg1 > 0 && arg2 > 0) {
                // Kernel fallback PC speaker driver
                unsigned int frequency = arg1;
                unsigned int milliseconds = arg2;
                if (frequency < 20u)  frequency = 20u;
                if (frequency > 20000u)  frequency = 20000u;
                unsigned int divisor = 1193182U / frequency;
                if (divisor == 0)       divisor = 1;
                if (divisor > 0xFFFF)   divisor = 0xFFFF;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(divisor & 0xFF));
                outb(0x42, (unsigned char)(divisor >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(milliseconds);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_CHIME: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->chime) {
                snd->chime();
                regs->eax = 0;
            } else {
                // Kernel fallback chime: 784 Hz (180ms) then 988 Hz (240ms)
                unsigned int d1 = 1193182U / 784;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(d1 & 0xFF));
                outb(0x42, (unsigned char)(d1 >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(180);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                msecwait(60);
                unsigned int d2 = 1193182U / 988;
                outb(0x43, 0xB6);
                outb(0x42, (unsigned char)(d2 & 0xFF));
                outb(0x42, (unsigned char)(d2 >> 8));
                outb(0x61, (unsigned char)(inb(0x61) | 0x03));
                msecwait(240);
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            }
            break;
        }

        case SYS_SOUND_SET_VOLUME: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->set_volume) {
                regs->eax = (unsigned int)snd->set_volume(arg1);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_PLAY_SAMPLE: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->play_sample) {
                regs->eax = (unsigned int)snd->play_sample(
                    (const unsigned char*)arg1, arg2, regs->edx);
            } else {
                regs->eax = (unsigned int)-1;
            }
            break;
        }

        case SYS_SOUND_STOP: {
            cyk_sound_driver_t* snd = modload_get_sound_driver();
            if (snd && snd->stop) {
                regs->eax = (unsigned int)snd->stop();
            } else {
                // Kernel fallback: silence the PC speaker
                outb(0x61, (unsigned char)(inb(0x61) & 0xFC));
                regs->eax = 0;
            }
            break;
        }

        case SYS_SOUND_STREAM_OPEN: {
            cyk_sound_driver_t* d = g_stream_driver ? g_stream_driver
                                                    : syscall_find_sound_driver(SOUND_CAP_STREAM);
            int r = -19; /* ENODEV */
            if (d) {
                r = d->stream_open(arg1);
                if (r > 0) g_stream_driver = d;
                else r = -22; /* EINVAL: unsupported rate */
            }
            regs->eax = (unsigned int)r;
            break;
        }

        case SYS_SOUND_STREAM_WRITE: {
            regs->eax = g_stream_driver
                ? (unsigned int)g_stream_driver->stream_write((const void*)arg1, arg2 & ~3u)
                : (unsigned int)-9; /* EBADF: no open stream */
            break;
        }

        case SYS_SOUND_STREAM_QUEUED: {
            regs->eax = g_stream_driver ? (unsigned int)g_stream_driver->stream_queued()
                                        : (unsigned int)-9;
            break;
        }

        case SYS_SOUND_STREAM_CLOSE: {
            if (g_stream_driver) {
                g_stream_driver->stream_close();
                g_stream_driver = (cyk_sound_driver_t*)0;
            }
            regs->eax = 0;
            break;
        }

        case SYS_SOUND_SPEAKER: {
            cyk_sound_driver_t* d = syscall_find_sound_driver(SOUND_CAP_SPEAKER);
            if (d) {
                d->tone_set(arg1);
                regs->eax = 0;
            } else {
                regs->eax = (unsigned int)-19;
            }
            break;
        }

        case SYS_SOUND_GET_CAPS: {
            /* Union of every loaded sound driver's capabilities. */
            cyk_sound_driver_t* drivers[8];
            int count = modload_get_all_sound_drivers(drivers, 8);
            unsigned int caps = SOUND_CAP_NONE;
            for (int i = 0; i < count; i++)
                if (drivers[i] && drivers[i]->get_caps) caps |= (unsigned int)drivers[i]->get_caps();
            regs->eax = caps;
            break;
        }
    }
}
