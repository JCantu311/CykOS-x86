#include "cykastd.h"
#include "ata.h"
#include "ahci.h"
#include "nvme.h"
#include "usb.h"
#include "idt.h"
#include "sched.h"
#include "paging.h"
#include "pci.h"

#define ATA_PRIMARY_BASE      0x1F0
#define ATA_SECONDARY_BASE    0x170
#define ATA_PRIMARY_CONTROL   0x3F6
#define ATA_SECONDARY_CONTROL 0x376

// ATA Commands
#define ATA_CMD_READ          0x20
#define ATA_CMD_WRITE         0x30
#define ATA_CMD_READ_MULTIPLE  0xC4
#define ATA_CMD_WRITE_MULTIPLE 0xC5
#define ATA_CMD_SET_MULTIPLE   0xC6
#define ATA_CMD_READ_DMA       0xC8
#define ATA_CMD_WRITE_DMA      0xCA
#define ATA_CMD_CACHE_FLUSH   0xE7
#define ATA_CMD_IDENTIFY      0xEC
#define ATA_CMD_IDENTIFY_PACKET 0xA1
#define ATA_CMD_PACKET        0xA0

// Status Bits
#define ATA_STATUS_ERR        0x01  // Error bit
#define ATA_STATUS_DRQ        0x08  // Data Request bit
#define ATA_STATUS_DF         0x20  // Drive Fault bit
#define ATA_STATUS_BSY        0x80  // Busy bit
#define ATA_POLL_LIMIT        1000000

static unsigned short ata_base_for_drive(unsigned char drive) {
    return drive < 2 ? ATA_PRIMARY_BASE : ATA_SECONDARY_BASE;
}

static unsigned short ata_control_for_drive(unsigned char drive) {
    return drive < 2 ? ATA_PRIMARY_CONTROL : ATA_SECONDARY_CONTROL;
}

static void ata_delay_400ns(unsigned short control) {
    inb(control);
    inb(control);
    inb(control);
    inb(control);
}

/* Polled transfers keep the CPU busy for milliseconds. Interrupts stay
 * enabled meanwhile so timer ticks are not lost (lost ticks make the clock
 * fall behind on hardware; KVM re-injects them later as a burst that runs the
 * clock far ahead), but task switches are blocked: the disk and filesystem
 * code is not reentrant. */
static void ata_install_irqs(void);

static unsigned int ata_io_begin(void) {
    ata_install_irqs();
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0" : "=r"(flags) :: "memory");
    sched_preempt_disable();
    if (idt_is_ready()) __asm__ volatile("sti" ::: "memory");
    return flags;
}

static void ata_io_end(unsigned int flags) {
    if (!(flags & 0x200u)) __asm__ volatile("cli" ::: "memory");
    sched_preempt_enable();
}

/* Waiting for the drive: a short busy-poll, then (when interrupts are on)
 * halt until the drive's completion interrupt or the next timer tick. Under
 * virtualization a CPU spinning on the status port also delays the emulated
 * disk itself; on hardware halting saves power. Gives up after the deadline. */
#define ATA_SPIN_POLLS   64u
#define ATA_TIMEOUT_MS   10000u

static int ata_interrupts_enabled(void) {
    unsigned int flags;
    __asm__ volatile("pushfl; popl %0" : "=r"(flags));
    return (flags & 0x200u) && idt_is_ready();
}

/* want_drq: wait for BSY clear and DRQ set; else just BSY clear. */
static int ata_wait(unsigned short base, unsigned short control, int want_drq) {
    ata_delay_400ns(control);
    int can_halt = ata_interrupts_enabled();
    unsigned int start = can_halt ? idt_get_millis() : 0;
    for (unsigned int polls = 0; ; polls++) {
        unsigned char status = inb(base + 7);
        if (status == 0 || status == 0xFF) return -1;
        if (!(status & ATA_STATUS_BSY)) {
            if (status & (ATA_STATUS_ERR | ATA_STATUS_DF)) return -1;
            if (!want_drq || (status & ATA_STATUS_DRQ)) return 0;
        }
        if (can_halt) {
            if (polls >= ATA_SPIN_POLLS) {
                if ((unsigned int)(idt_get_millis() - start) >= ATA_TIMEOUT_MS) return -1;
                __asm__ volatile("hlt" ::: "memory");
            }
        } else if (polls >= ATA_POLL_LIMIT) {
            return -1;
        }
    }
}

static int ata_wait_ready(unsigned short base, unsigned short control) {
    return ata_wait(base, control, 0);
}

static int ata_wait_drq(unsigned short base, unsigned short control) {
    return ata_wait(base, control, 1);
}

/* IRQ 14/15 only wake the waiting CPU; reading the status register
 * acknowledges the drive. */
static void ata_irq_handler(registers_t* regs) {
    (void)inb(regs->int_no == 46 ? ATA_PRIMARY_BASE + 7 : ATA_SECONDARY_BASE + 7);
    outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

static int g_ata_irqs_installed;

static void ata_install_irqs(void) {
    if (g_ata_irqs_installed || !idt_is_ready()) return;
    g_ata_irqs_installed = 1;
    register_interrupt_handler(46, ata_irq_handler);
    register_interrupt_handler(47, ata_irq_handler);
    idt_unmask_irq(14);
    idt_unmask_irq(15);
}

static unsigned char g_selected_drive;
static unsigned int g_drive_sector_count[4];
/* Sectors per DRQ block in READ/WRITE MULTIPLE mode (1 = plain commands).
 * Fewer handshakes per transfer; emulators handle a block per request. */
static unsigned char g_ata_multiple[4];
/* Drives (0-3) that transfer with bus-master DMA through the PCI IDE
 * controller; cleared again if a DMA transfer ever fails. */
static unsigned char g_ata_dma[4];
static unsigned short g_bmide_base;   /* bus-master registers, 0 if none */
static int g_ata_defer_flush;

void ata_set_defer_flush(int defer) {
    g_ata_defer_flush = defer ? 1 : 0;
}

static int ata_flush_cache_polled(void) {
    if (g_selected_drive >= USB_STORAGE_DRIVE_BASE) return 0;
    if (g_selected_drive == 0) {
        if (ahci_probe(&g_drive_sector_count[0])) return ahci_flush();
        if (nvme_probe(&g_drive_sector_count[0])) return nvme_flush();
    }
    unsigned short base = ata_base_for_drive(g_selected_drive);
    unsigned short control = ata_control_for_drive(g_selected_drive);
    if (ata_wait_ready(base, control) != 0) return -1;
    outb(base + 7, ATA_CMD_CACHE_FLUSH);
    if (ata_wait_ready(base, control) != 0) return -1;
    return 0;
}

int ata_select_drive(unsigned char drive) {
    if (drive >= 4u + USB_STORAGE_MAX_DEVICES) return -1;
    g_selected_drive = drive;
    return 0;
}

int ata_probe_drive(unsigned char drive) {
    if (drive >= 4u) return usb_storage_present((unsigned int)drive - USB_STORAGE_DRIVE_BASE);
    g_drive_sector_count[drive] = 0;

    /* Prefer a native AHCI controller for the primary disk, retaining legacy
     * IDE PIO when no supported AHCI SATA port is present. */
    if (drive == 0 && (ahci_probe(&g_drive_sector_count[drive]) ||
                       nvme_probe(&g_drive_sector_count[drive]))) return 1;

    unsigned short base = ata_base_for_drive(drive);
    unsigned short control = ata_control_for_drive(drive);
    outb(base + 6, (unsigned char)(0xA0 | ((drive & 1) << 4)));
    ata_delay_400ns(control);
    outb(base + 2, 0);
    outb(base + 3, 0);
    outb(base + 4, 0);
    outb(base + 5, 0);
    outb(base + 7, ATA_CMD_IDENTIFY);

    unsigned char status = inb(base + 7);
    if (status == 0 || status == 0xFF) return 0;

    unsigned int timeout = ATA_POLL_LIMIT;
    while ((status = inb(base + 7)) & ATA_STATUS_BSY) {
        if (status == 0 || status == 0xFF) return 0;
        if (--timeout == 0) return 0;
    }
    if (inb(base + 4) != 0 || inb(base + 5) != 0) return 0;
    if (status & (ATA_STATUS_ERR | ATA_STATUS_DF)) return 0;
    if (!(status & ATA_STATUS_DRQ)) return 0;

    unsigned short identify[256];
    for (int i = 0; i < 256; i++) identify[i] = inw(base);
    g_ata_multiple[drive] = 1;
    g_ata_dma[drive] = (identify[49] & (1u << 8)) != 0;   /* DMA supported */
    unsigned int max_multiple = identify[47] & 0xFFu;
    if ((identify[47] & 0xFF00u) == 0x8000u && max_multiple >= 2) {
        unsigned char wanted = 16;
        while (wanted > max_multiple) wanted >>= 1;
        outb(base + 2, wanted);
        outb(base + 7, ATA_CMD_SET_MULTIPLE);
        if (ata_wait_ready(base, control) == 0) g_ata_multiple[drive] = wanted;
    }
    if (identify[49] & (1 << 9)) {
        g_drive_sector_count[drive] = (unsigned int)identify[60] |
            ((unsigned int)identify[61] << 16);
        if (g_drive_sector_count[drive] > 0x10000000) {
            g_drive_sector_count[drive] = 0x10000000;
        }
    }
    return g_drive_sector_count[drive] != 0;
}

int ata_probe_atapi_drive(unsigned char drive) {
    if (drive >= 4) return 0;
    unsigned short base = ata_base_for_drive(drive);
    unsigned short control = ata_control_for_drive(drive);
    outb(base + 6, (unsigned char)(0xA0 | ((drive & 1) << 4)));
    ata_delay_400ns(control);
    outb(base + 2, 0);
    outb(base + 3, 0);
    outb(base + 4, 0);
    outb(base + 5, 0);
    outb(base + 7, ATA_CMD_IDENTIFY_PACKET);
    if (ata_wait_drq(base, control) != 0) return 0;

    unsigned short identify[256];
    for (int i = 0; i < 256; i++) identify[i] = inw(base);
    if (ata_wait_ready(base, control) != 0) return 0;
    return (identify[0] & 0xC000u) == 0x8000u;
}

static int ata_read_atapi_blocks_polled(unsigned char drive, unsigned int lba, unsigned char count, unsigned short* target_buf) {
    if (drive >= 4 || !count || count > 16 || !target_buf ||
        lba > 0xFFFFFFFFu - ((unsigned int)count - 1u)) return -1;
    unsigned short base = ata_base_for_drive(drive);
    unsigned short control = ata_control_for_drive(drive);
    if (ata_select_drive(drive) != 0) return -1;

    outb(base + 6, (unsigned char)(0xA0 | ((drive & 1) << 4)));
    ata_delay_400ns(control);
    if (ata_wait_ready(base, control) != 0) return -1;
    outb(base + 1, 0);       // PACKET feature: PIO data transfer
    unsigned int byte_limit = (unsigned int)count * 2048u;
    outb(base + 4, (unsigned char)byte_limit);
    outb(base + 5, (unsigned char)(byte_limit >> 8));
    outb(base + 7, ATA_CMD_PACKET);
    if (ata_wait_drq(base, control) != 0) return -1;

    unsigned char packet[12] = {
        0xA8, 0,
        (unsigned char)(lba >> 24), (unsigned char)(lba >> 16),
        (unsigned char)(lba >> 8), (unsigned char)lba,
        0, 0, 0, count, 0, 0
    };
    for (unsigned int i = 0; i < sizeof(packet); i += 2) {
        outw(base, (unsigned short)(packet[i] | ((unsigned short)packet[i + 1] << 8)));
    }

    unsigned int total_bytes = byte_limit;
    unsigned int transferred = 0;
    while (transferred < total_bytes) {
        if (ata_wait_drq(base, control) != 0) return -1;
        unsigned int bytes = (unsigned int)inb(base + 4) |
                             ((unsigned int)inb(base + 5) << 8);
        if (!bytes || (bytes & 1u) || bytes > total_bytes - transferred) return -1;
        /* One string instruction per DRQ block: under virtualization each
         * separate inw is a trap, which made a 256 MiB live image take
         * minutes to load. */
        unsigned short* dst = &target_buf[transferred / 2u];
        unsigned int words = bytes / 2u;
        asm volatile("cld; rep insw"
                     : "+D"(dst), "+c"(words)
                     : "d"(base)
                     : "memory");
        transferred += bytes;
    }
    return ata_wait_ready(base, control);
}

int ata_read_atapi_block(unsigned char drive, unsigned int lba, unsigned short* target_buf) {
    return ata_read_atapi_blocks(drive, lba, 1, target_buf);
}

/**
 * Reads sequential sectors using LBA28 PIO Mode
 * @param lba        The absolute sector number to start reading from
 * @param count      How many sectors to read
 * @param target_buf Target RAM address pointer to copy data into
 * @return           0 on success, -1 on failure
 */
/* ---- bus-master IDE DMA (PCI IDE controllers in compatibility mode) ---- */

#define BM_COMMAND 0
#define BM_STATUS  2
#define BM_PRD     4
#define BM_START   0x01
#define BM_TO_MEMORY 0x08          /* direction: device -> memory (reads) */
#define BM_ST_ACTIVE 0x01
#define BM_ST_ERROR  0x02
#define BM_ST_IRQ    0x04

typedef struct {
    unsigned int address;
    unsigned short bytes;          /* 0 means 64 KiB */
    unsigned short flags;          /* 0x8000: last entry */
} __attribute__((packed)) ata_prd_t;

static ata_prd_t g_ata_prd[8] __attribute__((aligned(16)));
static int g_bmide_probed;

/* Finds the IDE controller's bus-master block. Only controllers whose
 * channels use the legacy ports (which this driver drives) qualify. */
static void ata_dma_probe(void) {
    if (g_bmide_probed) return;
    g_bmide_probed = 1;
    static const unsigned char prog_ifs[] = { 0x80, 0x8A, 0x8F, 0x85, 0x05, 0x0A, 0x0F, 0x00 };
    for (unsigned int i = 0; i < sizeof(prog_ifs); i++) {
        pci_device_t dev;
        if (!pci_find_class_device(0x01, 0x01, prog_ifs[i], &dev)) continue;
        if (!(prog_ifs[i] & 0x80) || (prog_ifs[i] & 0x05)) return;   /* no bus master / native mode */
        unsigned int bar4 = pci_read_config_dword(dev.bus, dev.slot, dev.func, PCI_BAR4);
        if (!(bar4 & 1u) || !(bar4 & 0xFFFCu)) return;
        unsigned short command = pci_read_config_word(dev.bus, dev.slot, dev.func, PCI_COMMAND);
        pci_write_config_word(dev.bus, dev.slot, dev.func, PCI_COMMAND, (unsigned short)(command | 0x05u));
        g_bmide_base = (unsigned short)(bar4 & 0xFFFCu);
        return;
    }
}

/* Builds the PRD table for a physically contiguous buffer. */
static int ata_dma_build_prd(unsigned int address, unsigned int bytes) {
    unsigned int n = 0;
    while (bytes) {
        if (n == sizeof(g_ata_prd) / sizeof(g_ata_prd[0])) return -1;
        unsigned int to_boundary = 0x10000u - (address & 0xFFFFu);   /* entries may not cross 64 KiB */
        unsigned int chunk = bytes < to_boundary ? bytes : to_boundary;
        g_ata_prd[n].address = address;
        g_ata_prd[n].bytes = (unsigned short)(chunk & 0xFFFFu);
        g_ata_prd[n].flags = 0;
        address += chunk;
        bytes -= chunk;
        n++;
    }
    if (!n) return -1;
    g_ata_prd[n - 1].flags = 0x8000u;
    return 0;
}

/* One READ/WRITE DMA command. Returns 0, or -1 (the caller falls back to PIO). */
static int ata_dma_transfer(unsigned int lba, unsigned char count, void* buffer, int write) {
    unsigned char drive = g_selected_drive;
    unsigned short base = ata_base_for_drive(drive);
    unsigned short control = ata_control_for_drive(drive);
    unsigned short bm = (unsigned short)(g_bmide_base + (drive < 2 ? 0 : 8));
    unsigned int bytes = (unsigned int)count * 512u;
    if (((unsigned int)buffer & 1u) || !paging_is_identity_range((unsigned int)buffer, bytes) ||
        ata_dma_build_prd((unsigned int)buffer, bytes) != 0) return -1;

    outb(base + 6, (unsigned char)(0xE0 | ((drive & 1) << 4) | ((lba >> 24) & 0x0F)));
    ata_delay_400ns(control);
    if (ata_wait_ready(base, control) != 0) return -1;

    outb(bm + BM_COMMAND, 0);
    outl(bm + BM_PRD, (unsigned int)g_ata_prd);
    outb(bm + BM_STATUS, (unsigned char)(inb(bm + BM_STATUS) | BM_ST_ERROR | BM_ST_IRQ));   /* clear */
    outb(bm + BM_COMMAND, write ? 0 : BM_TO_MEMORY);

    outb(base + 2, count);
    outb(base + 3, (unsigned char)lba);
    outb(base + 4, (unsigned char)(lba >> 8));
    outb(base + 5, (unsigned char)(lba >> 16));
    outb(base + 7, write ? ATA_CMD_WRITE_DMA : ATA_CMD_READ_DMA);
    outb(bm + BM_COMMAND, (unsigned char)((write ? 0 : BM_TO_MEMORY) | BM_START));

    int can_halt = ata_interrupts_enabled();
    unsigned int start = can_halt ? idt_get_millis() : 0;
    int result = -1;
    for (unsigned int polls = 0; ; polls++) {
        unsigned char st = inb(bm + BM_STATUS);
        if (st & BM_ST_ERROR) break;
        if ((st & BM_ST_IRQ) || !(st & BM_ST_ACTIVE)) {
            unsigned char dev = inb(base + 7);
            if (!(dev & ATA_STATUS_BSY)) {
                result = (dev & (ATA_STATUS_ERR | ATA_STATUS_DF)) ? -1 : 0;
                break;
            }
        }
        if (can_halt) {
            if (polls >= ATA_SPIN_POLLS) {
                if ((unsigned int)(idt_get_millis() - start) >= ATA_TIMEOUT_MS) break;
                __asm__ volatile("hlt" ::: "memory");
            }
        } else if (polls >= ATA_POLL_LIMIT) {
            break;
        }
    }
    outb(bm + BM_COMMAND, 0);
    outb(bm + BM_STATUS, (unsigned char)(inb(bm + BM_STATUS) | BM_ST_ERROR | BM_ST_IRQ));
    (void)inb(base + 7);
    if (result != 0) {
        /* Stop using DMA on this drive; let the device settle for PIO. */
        g_ata_dma[drive] = 0;
        outb(control, 0x04);   /* software reset */
        ata_delay_400ns(control);
        outb(control, 0x00);
        (void)ata_wait_ready(base, control);
    }
    return result;
}

static int ata_dma_usable(void) {
    if (g_selected_drive >= 4 || !g_ata_dma[g_selected_drive]) return 0;
    ata_dma_probe();
    return g_bmide_base != 0;
}

static int ata_read_sectors_polled(unsigned int lba, unsigned char count, unsigned short* target_buf) {
    if (g_selected_drive >= USB_STORAGE_DRIVE_BASE) {
        if (!target_buf || !count) return -1;
        return usb_storage_read_sectors((unsigned int)g_selected_drive - USB_STORAGE_DRIVE_BASE,
                                        lba, count, target_buf);
    }
    if (g_selected_drive == 0) {
        if (ahci_probe(&g_drive_sector_count[0]))
            return ahci_read_sectors(lba, count, target_buf);
        if (nvme_probe(&g_drive_sector_count[0]))
            return nvme_read_sectors(lba, count, target_buf);
    }
    unsigned short base = ata_base_for_drive(g_selected_drive);
    unsigned short control = ata_control_for_drive(g_selected_drive);
    if (!target_buf || count == 0 || lba > 0x0FFFFFFF ||
        (unsigned int)count - 1 > 0x0FFFFFFF - lba) {
        return -1;
    }

    if (ata_dma_usable() && ata_dma_transfer(lba, count, target_buf, 0) == 0) return 0;

    outb(base + 6, (unsigned char)(0xE0 | ((g_selected_drive & 1) << 4) | ((lba >> 24) & 0x0F)));
    ata_delay_400ns(control);
    if (ata_wait_ready(base, control) != 0) return -1;

    outb(base + 2, count);
    outb(base + 3, (unsigned char)(lba));
    outb(base + 4, (unsigned char)(lba >> 8));
    outb(base + 5, (unsigned char)(lba >> 16));

    unsigned int block = g_ata_multiple[g_selected_drive] > 1 ? g_ata_multiple[g_selected_drive] : 1;
    outb(base + 7, block > 1 ? ATA_CMD_READ_MULTIPLE : ATA_CMD_READ);

    /* One DRQ block (1 or `block` sectors) per data request. */
    for (unsigned int done = 0; done < count;) {
        if (ata_wait_drq(base, control) != 0) return -1;
        unsigned int sectors = count - done < block ? count - done : block;
        unsigned short* dst = &target_buf[done * 256u];
        unsigned int words = sectors * 256u;
        asm volatile("cld; rep insw"
                     : "+D"(dst), "+c"(words)
                     : "d"(base)
                     : "memory");
        done += sectors;
    }
    return 0;
}

/**
 * Writes sequential sectors using LBA28 PIO Mode
 * @param lba        The absolute sector number to write to
 * @param count      How many sectors to write
 * @param source_buf Source RAM address pointer containing data to write
 * @return           0 on success, -1 on failure
 */
static int ata_write_sectors_polled(unsigned int lba, unsigned char count, const unsigned short* source_buf) {
    if (g_selected_drive >= USB_STORAGE_DRIVE_BASE) {
        if (!source_buf || !count) return -1;
        return usb_storage_write_sectors((unsigned int)g_selected_drive - USB_STORAGE_DRIVE_BASE,
                                         lba, count, source_buf);
    }
    if (g_selected_drive == 0) {
        /* Like the IDE path: flush after each write unless the caller
         * (a filesystem operation) flushes once at its end. */
        if (ahci_probe(&g_drive_sector_count[0])) {
            int r = ahci_write_sectors(lba, count, source_buf);
            return r == 0 && !g_ata_defer_flush ? ahci_flush() : r;
        }
        if (nvme_probe(&g_drive_sector_count[0])) {
            int r = nvme_write_sectors(lba, count, source_buf);
            return r == 0 && !g_ata_defer_flush ? nvme_flush() : r;
        }
    }
    unsigned short base = ata_base_for_drive(g_selected_drive);
    unsigned short control = ata_control_for_drive(g_selected_drive);
    if (!source_buf || count == 0 || lba > 0x0FFFFFFF ||
        (unsigned int)count - 1 > 0x0FFFFFFF - lba) {
        return -1;
    }

    if (ata_dma_usable() && ata_dma_transfer(lba, count, (void*)source_buf, 1) == 0) {
        if (!g_ata_defer_flush) {
            outb(base + 7, ATA_CMD_CACHE_FLUSH);
            if (ata_wait_ready(base, control) != 0) return -1;
        }
        return 0;
    }

    outb(base + 6, (unsigned char)(0xE0 | ((g_selected_drive & 1) << 4) | ((lba >> 24) & 0x0F)));
    ata_delay_400ns(control);
    if (ata_wait_ready(base, control) != 0) return -1;

    outb(base + 2, count);
    outb(base + 3, (unsigned char)(lba));
    outb(base + 4, (unsigned char)(lba >> 8));
    outb(base + 5, (unsigned char)(lba >> 16));
    
    unsigned int block = g_ata_multiple[g_selected_drive] > 1 ? g_ata_multiple[g_selected_drive] : 1;
    outb(base + 7, block > 1 ? ATA_CMD_WRITE_MULTIPLE : ATA_CMD_WRITE);

    for (unsigned int done = 0; done < count;) {
        if (ata_wait_drq(base, control) != 0) return -1;
        unsigned int sectors = count - done < block ? count - done : block;
        const unsigned short* src = &source_buf[done * 256u];
        unsigned int words = sectors * 256u;
        asm volatile("cld; rep outsw"
                     : "+S"(src), "+c"(words)
                     : "d"(base)
                     : "memory");
        done += sectors;
    }

    // The device remains busy while it commits the PIO data. Do not issue
    // another command until that transfer has completed (VirtualBox PIIX3
    // rejects FLUSH CACHE while BSY is still set).
    if (ata_wait_ready(base, control) != 0) return -1;

    // 5. Commit data to disk and wait until controller is ready
    if (!g_ata_defer_flush) {
        outb(base + 7, ATA_CMD_CACHE_FLUSH);
        if (ata_wait_ready(base, control) != 0) return -1;
    }

    return 0;
}

/* AHCI, NVMe and USB controllers reach memory by physical address. Buffers
 * that are not identity-mapped (process memory backed by page frames) or not
 * dword aligned go through this kernel buffer instead. */
#define ATA_BOUNCE_SECTORS 16u
static unsigned short g_ata_bounce[ATA_BOUNCE_SECTORS * 256u] __attribute__((aligned(16)));

static int ata_needs_bounce(const void* buffer, unsigned int sectors) {
    int dma = g_selected_drive >= USB_STORAGE_DRIVE_BASE ||
              (g_selected_drive == 0 && (ahci_probe(&g_drive_sector_count[0]) ||
                                          nvme_probe(&g_drive_sector_count[0]))) ||
              ata_dma_usable();
    if (!dma || !buffer) return 0;
    return ((unsigned int)buffer & 3u) != 0 ||
           !paging_is_identity_range((unsigned int)buffer, sectors * 512u);
}

int ata_read_sectors(unsigned int lba, unsigned char count, unsigned short* target_buf) {
    unsigned int flags = ata_io_begin();
    int result;
    if (ata_needs_bounce(target_buf, count)) {
        result = 0;
        for (unsigned int done = 0; done < count && result == 0;) {
            unsigned int chunk = count - done < ATA_BOUNCE_SECTORS ? count - done : ATA_BOUNCE_SECTORS;
            result = ata_read_sectors_polled(lba + done, (unsigned char)chunk, g_ata_bounce);
            if (result == 0) memcpy(target_buf + done * 256u, g_ata_bounce, chunk * 512u);
            done += chunk;
        }
    } else {
        result = ata_read_sectors_polled(lba, count, target_buf);
    }
    ata_io_end(flags);
    return result;
}

int ata_write_sectors(unsigned int lba, unsigned char count, const unsigned short* source_buf) {
    unsigned int flags = ata_io_begin();
    int result;
    if (ata_needs_bounce(source_buf, count)) {
        result = 0;
        for (unsigned int done = 0; done < count && result == 0;) {
            unsigned int chunk = count - done < ATA_BOUNCE_SECTORS ? count - done : ATA_BOUNCE_SECTORS;
            memcpy(g_ata_bounce, source_buf + done * 256u, chunk * 512u);
            result = ata_write_sectors_polled(lba + done, (unsigned char)chunk, g_ata_bounce);
            done += chunk;
        }
    } else {
        result = ata_write_sectors_polled(lba, count, source_buf);
    }
    ata_io_end(flags);
    return result;
}

int ata_flush_cache(void) {
    unsigned int flags = ata_io_begin();
    int result = ata_flush_cache_polled();
    ata_io_end(flags);
    return result;
}

int ata_read_atapi_blocks(unsigned char drive, unsigned int lba, unsigned char count, unsigned short* target_buf) {
    unsigned int flags = ata_io_begin();
    int result = ata_read_atapi_blocks_polled(drive, lba, count, target_buf);
    ata_io_end(flags);
    return result;
}

/**
 * Diagnostic Verification Test for Hard Disk I/O
 * @return 0 on success, 1 on failure
 */
int disk_test(void) {
    unsigned short first_read[256];
    unsigned short second_read[256];

    if (ata_select_drive(0) != 0 || !ata_probe_drive(0) ||
        g_drive_sector_count[0] == 0) return 1;

    unsigned int last_lba = g_drive_sector_count[0] - 1;
    unsigned int sectors[] = {0, 1, 100, 2048, last_lba / 2, last_lba};
    for (unsigned int i = 0; i < sizeof(sectors) / sizeof(sectors[0]); i++) {
        if (sectors[i] > last_lba) continue;
        int duplicate = 0;
        for (unsigned int previous = 0; previous < i; previous++) {
            if (sectors[previous] == sectors[i]) duplicate = 1;
        }
        if (duplicate) continue;
        if (ata_read_sectors(sectors[i], 1, first_read) != 0 ||
            ata_read_sectors(sectors[i], 1, second_read) != 0 ||
            memcmp(first_read, second_read, sizeof(first_read)) != 0) {
            return 1;
        }
    }
    return 0;
}
