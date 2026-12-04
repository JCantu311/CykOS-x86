#include "paging.h"
#include "heap.h"
#include "cykastd.h"
#include "e820.h"
#include "shm.h"

#define PAGE_SIZE 4096u
#define PAGE_MASK 0xFFFFF000u
#define PAGE_PRESENT 0x001u
#define PAGE_WRITE   0x002u
#define PAGE_USER    0x004u
#define PAGE_LARGE   0x080u
#define PAGE_PWT     0x008u
#define PAGE_PCD     0x010u
#define PAGE_DEVICE  0x200u /* OS-available bit: device memory, not owned by the PMM */
#define PAGE_SHARED  0x400u /* OS-available bit: shared memory frame, owned by shm.c */
#define PAGE_NOT_OWNED (PAGE_DEVICE | PAGE_SHARED)   /* frames a space must not free or copy */
#define LARGE_PAGE_SIZE 0x400000u
#define MANAGED_LIMIT 0x02000000u
#define USER_VIRT_LIMIT 0x60000000u /* 1.5 GiB per-process user virtual address limit */
#define EXT_DIR_START 8u
#define EXT_DIR_COUNT 376u /* PDEs 8..383 cover 32 MiB..1.5 GiB */

#define PMM_MAX_PAGES 393216u /* Cap managed physical memory at 1.5 GiB. */

struct paging_space {
    unsigned int* page_directory;
    unsigned int* low_page_tables;
    unsigned int cr3;
    void* allocation;          /* heap block holding the tables, or 0 */
    unsigned int frames;       /* first of 9 physical frames holding them, or 0 */
    unsigned int* ext_tables[EXT_DIR_COUNT];
    void* ext_allocs[EXT_DIR_COUNT];
    struct paging_space* next;   /* every live address space (g_spaces) */
};

/* Keep the low 32 MiB in 4 KiB pages so app mappings can be isolated per process. */
static unsigned int* g_page_directory;
static unsigned int* g_low_page_tables;
static void* g_page_structure_allocation;
static int g_paging_ready;
static paging_space_t* g_active_space;
static paging_space_t* g_spaces;

static unsigned int g_pmm_base;
static unsigned int g_pmm_page_count;
static unsigned char* g_pmm_bitmap;
static unsigned int g_pmm_hint;
static int g_has_pse_window;
/* Write-combining through the PAT: entry 1 (PWT set, PCD clear) is WC
 * instead of write-through. Pages in [g_wc_base, g_wc_end) - the
 * framebuffer the display driver registers - are mapped with it; other
 * device memory stays uncached. */
static int g_pat_wc;
static unsigned int g_wc_base, g_wc_end;

#define KPHYS_WINDOW_BASE USER_VIRT_LIMIT /* Maps physical memory above user space. */

static inline void* phys_to_kvirt(unsigned int phys) {
    return (void*)(g_has_pse_window ? (KPHYS_WINDOW_BASE + phys) : phys);
}

#define MULTIBOOT_DISK_INFO  0x04E0u   /* magic, address, bytes (uefi_entry.asm) */
#define MULTIBOOT_DISK_MAGIC 0x554B5943u

/* Marks the frames of [start, end) used or free. A used mark covers every
 * frame the range touches; a free mark only whole frames inside it. */
static void pmm_mark_range(unsigned int start, unsigned int end, int used) {
    if (!g_pmm_bitmap || end <= start) return;
    unsigned int pmm_end = g_pmm_base + g_pmm_page_count * PAGE_SIZE;
    unsigned int first = used ? (start & PAGE_MASK) : ((start + PAGE_SIZE - 1u) & PAGE_MASK);
    unsigned int last = used ? end : (end & PAGE_MASK);   /* exclusive */
    if (!used && first < start) return;   /* rounding overflowed */
    if (first < g_pmm_base) first = g_pmm_base;
    if (last > pmm_end) last = pmm_end;
    for (unsigned int address = first; address < last; address += PAGE_SIZE) {
        unsigned int i = (address - g_pmm_base) / PAGE_SIZE;
        if (used) g_pmm_bitmap[i >> 3] |= (unsigned char)(1u << (i & 7u));
        else g_pmm_bitmap[i >> 3] &= (unsigned char)~(1u << (i & 7u));
        if (address > 0xFFFFFFFFu - PAGE_SIZE) break;
    }
}

void paging_reserve_physical(unsigned int start, unsigned int length) {
    if (length && start <= 0xFFFFFFFFu - length) pmm_mark_range(start, start + length, 1);
}

void paging_release_physical(unsigned int start, unsigned int length) {
    if (!length || start > 0xFFFFFFFFu - length) return;
    unsigned int end = start + length;
    const e820_entry_t* entries = e820_entries();
    unsigned int count = e820_count();
    if (count == 0) {
        pmm_mark_range(start, end, 0);
        return;
    }
    /* Free only what the memory map calls usable, as pmm_init did. */
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned int i = 0; i < count; i++) {
            unsigned int s, e;
            int usable = entries[i].type == E820_TYPE_USABLE;
            if (usable != (pass == 0) || !e820_entry_range(&entries[i], &s, &e)) continue;
            if (s < start) s = start;
            if (e > end) e = end;
            pmm_mark_range(s, e, !usable);
        }
    }
}

static void pmm_init(void) {
    unsigned int usable_end = heap_get_usable_memory_end() & PAGE_MASK;
    unsigned int base = 0;
    if (usable_end > 0x03000000u) {
        base = 0x03000000u; /* Start above 48 MiB (preserves low 32 MiB + 16 MiB live ramdisk) */
    } else if (usable_end > 0x01800000u) {
        base = 0x01800000u; /* Fallback for smaller VMs */
    } else {
        g_pmm_base = 0;
        g_pmm_page_count = 0;
        g_pmm_bitmap = (void*)0;
        return;
    }

    unsigned int pages = (usable_end - base) / PAGE_SIZE;
    if (pages > PMM_MAX_PAGES) pages = PMM_MAX_PAGES;
    unsigned int bitmap_bytes = (pages + 7u) / 8u;
    g_pmm_bitmap = (unsigned char*)malloc(bitmap_bytes);
    if (!g_pmm_bitmap) {
        g_pmm_base = 0;
        g_pmm_page_count = 0;
        return;
    }
    /* Hand out only frames the memory map calls usable: start with every
     * frame taken, free the usable entries, then take back any frame a
     * reserved entry overlaps (firmware maps may overlap). */
    memset(g_pmm_bitmap, 0xFF, bitmap_bytes);
    g_pmm_base = base;
    g_pmm_page_count = pages;
    g_pmm_hint = 0;
    const e820_entry_t* entries = e820_entries();
    unsigned int count = e820_count();
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned int i = 0; i < count; i++) {
            unsigned int start, end;
            int usable = entries[i].type == E820_TYPE_USABLE;
            if (usable != (pass == 0) || !e820_entry_range(&entries[i], &start, &end)) continue;
            pmm_mark_range(start, end, !usable);
        }
    }
    if (count == 0) pmm_mark_range(base, usable_end, 0);
    /* The live session's disk image, until ext2 has copied it. */
    volatile unsigned int* module = (volatile unsigned int*)MULTIBOOT_DISK_INFO;
    if (module[0] == MULTIBOOT_DISK_MAGIC && module[1] <= 0xFFFFFFFFu - module[2])
        pmm_mark_range(module[1], module[1] + module[2], 1);
}

static unsigned int pmm_alloc_page(void) {
    if (!g_pmm_bitmap || !g_pmm_page_count) return 0;
    for (unsigned int n = 0; n < g_pmm_page_count; n++) {
        unsigned int i = g_pmm_hint + n;
        if (i >= g_pmm_page_count) i -= g_pmm_page_count;
        if ((g_pmm_bitmap[i >> 3] & (1u << (i & 7u))) == 0) {
            g_pmm_bitmap[i >> 3] |= (unsigned char)(1u << (i & 7u));
            g_pmm_hint = (i + 1u < g_pmm_page_count) ? (i + 1u) : 0u;
            unsigned int addr = g_pmm_base + i * PAGE_SIZE;
            memset(phys_to_kvirt(addr), 0, PAGE_SIZE);
            return addr;
        }
    }
    return 0;
}

/* `count` physically contiguous zeroed frames, or 0. */
static unsigned int pmm_alloc_contiguous(unsigned int count) {
    if (!g_pmm_bitmap || !count || count > g_pmm_page_count) return 0;
    unsigned int run = 0;
    for (unsigned int i = 0; i < g_pmm_page_count; i++) {
        if (g_pmm_bitmap[i >> 3] & (1u << (i & 7u))) { run = 0; continue; }
        if (++run < count) continue;
        unsigned int first = i + 1u - count;
        for (unsigned int k = first; k <= i; k++) g_pmm_bitmap[k >> 3] |= (unsigned char)(1u << (k & 7u));
        unsigned int addr = g_pmm_base + first * PAGE_SIZE;
        for (unsigned int k = 0; k < count; k++) memset(phys_to_kvirt(addr + k * PAGE_SIZE), 0, PAGE_SIZE);
        return addr;
    }
    return 0;
}

static void pmm_free_page(unsigned int addr) {
    if (!g_pmm_bitmap || !g_pmm_page_count || addr < g_pmm_base) return;
    unsigned int idx = (addr - g_pmm_base) / PAGE_SIZE;
    if (idx < g_pmm_page_count) {
        g_pmm_bitmap[idx >> 3] &= (unsigned char)~(1u << (idx & 7u));
        if (idx < g_pmm_hint) g_pmm_hint = idx;
    }
}

static int pmm_owns_page(unsigned int addr) {
    if (!g_pmm_bitmap || !g_pmm_page_count || addr < g_pmm_base) return 0;
    unsigned int idx = (addr - g_pmm_base) / PAGE_SIZE;
    return idx < g_pmm_page_count;
}

static int paging_cpu_has_pse(void) {
    unsigned int original_flags, toggled_flags;
    __asm__ volatile(
        "pushfl\n\t"
        "popl %0\n\t"
        "movl %0, %1\n\t"
        "xorl $0x00200000, %1\n\t"
        "pushl %1\n\t"
        "popfl\n\t"
        "pushfl\n\t"
        "popl %1\n\t"
        "pushl %0\n\t"
        "popfl"
        : "=&r"(original_flags), "=&r"(toggled_flags)
        :
        : "cc", "memory");
    if (((original_flags ^ toggled_flags) & 0x00200000u) == 0) return 0;

    unsigned int eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 3)) != 0;
}

static void paging_flush_tlb(void) {
    unsigned int cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("movl %0, %%cr3" : : "r"(cr3) : "memory");
}

/* Makes PAT entry 1 write-combining when the CPU has a PAT. Nothing maps
 * PWT without PCD before this, so no page changes type under it. */
static void paging_init_pat(void) {
    unsigned int eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 16))) return;   /* no PAT */
    unsigned int lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x277u));
    lo = (lo & ~0x0000FF00u) | 0x00000100u;   /* PA1 = WC (01) */
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(0x277u) : "memory");
    __asm__ volatile("wbinvd" ::: "memory");
    g_pat_wc = 1;
}

/* Cache bits for a device page: WC inside the registered range. */
static unsigned int device_cache_bits(unsigned int physical) {
    if (g_pat_wc && physical >= g_wc_base && physical < g_wc_end) return PAGE_PWT;
    return PAGE_PWT | PAGE_PCD;
}

int paging_set_write_combining(unsigned int physical, unsigned int length) {
    if (!length || physical > 0xFFFFFFFFu - (length - 1u)) return -1;
    unsigned int last = physical + (length - 1u);
    g_wc_base = physical & PAGE_MASK;
    g_wc_end = last >= 0xFFFFF000u ? 0xFFFFFFFFu : (last + PAGE_SIZE) & PAGE_MASK;
    return g_pat_wc ? 0 : -1;
}

int paging_init(void) {
    if (g_paging_ready) return 0;

    pmm_init();

    /* The heap is initialized before paging; keep the 36 KiB tables out of
       the already crowded kernel BSS and retain their allocation forever. */
    g_page_structure_allocation = malloc(9u * PAGE_SIZE + PAGE_SIZE - 1u);
    if (!g_page_structure_allocation) return -1;
    unsigned int aligned = ((unsigned int)g_page_structure_allocation + PAGE_SIZE - 1u) & PAGE_MASK;
    g_page_directory = (unsigned int*)aligned;
    g_low_page_tables = (unsigned int*)(aligned + PAGE_SIZE);

    int has_pse = paging_cpu_has_pse();
    g_has_pse_window = has_pse;
    if (has_pse) paging_init_pat();   /* CPUID works; every CPU with a PAT has PSE */
    for (unsigned int directory = 0; directory < 1024; directory++) {
        if (has_pse) {
            unsigned int base = directory * LARGE_PAGE_SIZE;
            g_page_directory[directory] = base | PAGE_PRESENT | PAGE_WRITE | PAGE_LARGE;
        } else {
            g_page_directory[directory] = 0;
        }
    }
    if (has_pse) {
        /* Map physical 0..1.5 GiB at 0x60000000..0xC0000000 (supervisor-only)
         * so PMM zeroing/cloning never collides with user virtual mappings. */
        for (unsigned int d = 0; d < 384u; d++) {
            unsigned int directory = KPHYS_WINDOW_BASE / LARGE_PAGE_SIZE + d;
            g_page_directory[directory] = (d * LARGE_PAGE_SIZE) |
                                          PAGE_PRESENT | PAGE_WRITE | PAGE_LARGE;
        }
    }

    for (unsigned int table = 0; table < 8; table++) {
        for (unsigned int page = 0; page < 1024; page++) {
            unsigned int address = table * LARGE_PAGE_SIZE + page * PAGE_SIZE;
            g_low_page_tables[table * 1024u + page] = address | PAGE_PRESENT | PAGE_WRITE;
        }
        g_page_directory[table] = (unsigned int)(g_low_page_tables + table * 1024u) |
                                  PAGE_PRESENT | PAGE_WRITE;
    }

    unsigned int directory_address = (unsigned int)g_page_directory;
    __asm__ volatile("movl %0, %%cr3" : : "r"(directory_address) : "memory");

    if (has_pse) {
        unsigned int cr4;
        __asm__ volatile("movl %%cr4, %0" : "=r"(cr4));
        cr4 |= 1u << 4; /* PSE for the rest of the identity map. */
        __asm__ volatile("movl %0, %%cr4" : : "r"(cr4) : "memory");
    }

    unsigned int cr0;
    __asm__ volatile("movl %%cr0, %0" : "=r"(cr0));
    cr0 |= (1u << 31) | (1u << 16); /* PG and supervisor write protection. */
    __asm__ volatile("movl %0, %%cr0" : : "r"(cr0) : "memory");
    g_active_space = (void*)0;
    g_paging_ready = 1;
    return 0;
}

int paging_map_identity_range(unsigned int address, unsigned int length) {
    if (!g_paging_ready || !length || address > 0xFFFFFFFFu - length) return -1;
    unsigned int first_directory = address / LARGE_PAGE_SIZE;
    unsigned int last_directory = (address + length - 1u) / LARGE_PAGE_SIZE;
    for (unsigned int directory = first_directory; directory <= last_directory; directory++) {
        unsigned int pde = g_page_directory[directory];
        if (pde & PAGE_PRESENT) continue;
        /* Page tables must be page aligned; malloc only guarantees 8 bytes.
         * The allocation is kept for as long as the mapping exists. */
        void* allocation = kmalloc(PAGE_SIZE * 2u - 1u);
        if (!allocation) return -1;
        unsigned int* table = (unsigned int*)(((unsigned int)allocation + PAGE_SIZE - 1u) & PAGE_MASK);
        unsigned int base = directory * LARGE_PAGE_SIZE;
        for (unsigned int page = 0; page < 1024; page++)
            table[page] = (base + page * PAGE_SIZE) | PAGE_PRESENT | PAGE_WRITE;
        g_page_directory[directory] = (unsigned int)table | PAGE_PRESENT | PAGE_WRITE;
        if (g_active_space && directory >= 8u) {
            g_active_space->page_directory[directory] = g_page_directory[directory];
        }
    }
    paging_flush_tlb();
    return 0;
}

/* Split large identity pages where needed and map device registers uncached. */
int paging_map_mmio_range(unsigned int address, unsigned int length) {
    if (!g_paging_ready || !length || address > 0xFFFFFFFFu - length) return -1;
    unsigned int first = address & PAGE_MASK;
    unsigned int last = (address + length - 1u) & PAGE_MASK;
    for (unsigned int page_address = first;; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        unsigned int pde = g_page_directory[directory];
        unsigned int* table;
        if (pde & PAGE_LARGE) {
            void* allocation = kmalloc(PAGE_SIZE * 2u - 1u);
            if (!allocation) return -1;
            unsigned int table_address = ((unsigned int)allocation + PAGE_SIZE - 1u) & PAGE_MASK;
            table = (unsigned int*)table_address;
            unsigned int base = directory * LARGE_PAGE_SIZE;
            for (unsigned int i = 0; i < 1024; ++i)
                table[i] = (base + i * PAGE_SIZE) | PAGE_PRESENT | PAGE_WRITE;
            g_page_directory[directory] = table_address | PAGE_PRESENT | PAGE_WRITE;
            if (g_active_space && directory >= 8u) {
                g_active_space->page_directory[directory] = g_page_directory[directory];
            }
        } else {
            if (!(pde & PAGE_PRESENT)) return -1;
            table = (unsigned int*)(pde & PAGE_MASK);
        }
        table[page] = (table[page] & ~(PAGE_PWT | PAGE_PCD)) | device_cache_bits(page_address);
        if (page_address == last) break;
    }
    paging_flush_tlb();
    return 0;
}

int paging_set_user_range(unsigned int address, unsigned int length, int user) {
    if (!g_paging_ready || length == 0 || address >= MANAGED_LIMIT ||
        length > MANAGED_LIMIT - address) return -1;

    unsigned int* pd = g_active_space ? g_active_space->page_directory : g_page_directory;
    unsigned int* pt = g_active_space ? g_active_space->low_page_tables : g_low_page_tables;

    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > MANAGED_LIMIT || end < address) return -1;

    for (unsigned int page_address = first; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        unsigned int entry = pt[directory * 1024u + page];
        if (user) entry |= PAGE_USER;
        else entry &= ~PAGE_USER;
        pt[directory * 1024u + page] = entry;
    }

    /* User access is permitted only when both the PDE and PTE have U/S set. */
    unsigned int first_directory = first / LARGE_PAGE_SIZE;
    unsigned int last_directory = (end - 1u) / LARGE_PAGE_SIZE;
    for (unsigned int directory = first_directory; directory <= last_directory; directory++) {
        int has_user_page = 0;
        for (unsigned int page = 0; page < 1024; page++) {
            if (pt[directory * 1024u + page] & PAGE_USER) {
                has_user_page = 1;
                break;
            }
        }
        if (has_user_page) pd[directory] |= PAGE_USER;
        else pd[directory] &= ~PAGE_USER;
    }

    paging_flush_tlb();
    return 0;
}

int paging_user_range_valid(unsigned int address, unsigned int length) {
    if (!g_paging_ready || length == 0 || address >= USER_VIRT_LIMIT ||
        length > USER_VIRT_LIMIT - address) return 0;

    unsigned int* pd = g_active_space ? g_active_space->page_directory : g_page_directory;
    unsigned int* pt = g_active_space ? g_active_space->low_page_tables : g_low_page_tables;

    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > USER_VIRT_LIMIT || end < address) return 0;
    for (unsigned int page_address = first; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        if (!(pd[directory] & PAGE_USER)) return 0;
        if (directory < EXT_DIR_START) {
            if (!(pt[directory * 1024u + page] & PAGE_USER)) return 0;
        } else {
            if (!g_active_space) return 0;
            unsigned int* ext = g_active_space->ext_tables[directory - EXT_DIR_START];
            if (!ext || !(ext[page] & PAGE_USER)) return 0;
        }
    }
    return 1;
}

paging_space_t* paging_create_address_space(void) {
    if (!g_paging_ready) return (void*)0;

    paging_space_t* space = (paging_space_t*)kmalloc(sizeof(paging_space_t));
    if (!space) return (void*)0;
    memset(space, 0, sizeof(*space));

    /* Page directory + eight low page tables (36 KiB): physical frames when
     * the kernel can reach them through its window, else the kernel heap
     * (which is only 4 MiB and would cap the number of processes). */
    unsigned int directory_phys;
    if (g_has_pse_window && (directory_phys = pmm_alloc_contiguous(9u)) != 0) {
        space->allocation = (void*)0;
        space->frames = directory_phys;
        space->page_directory = (unsigned int*)phys_to_kvirt(directory_phys);
    } else {
        void* alloc = kmalloc(9u * PAGE_SIZE + PAGE_SIZE - 1u);
        if (!alloc) {
            free(space);
            return (void*)0;
        }
        directory_phys = ((unsigned int)alloc + PAGE_SIZE - 1u) & PAGE_MASK;
        space->allocation = alloc;
        space->page_directory = (unsigned int*)directory_phys;
    }
    space->low_page_tables = space->page_directory + 1024u;
    space->cr3 = directory_phys;

    /* Mirror kernel/MMIO PDEs above 32 MiB from the template directory. */
    for (unsigned int dir = 0; dir < 1024u; dir++) {
        space->page_directory[dir] = g_page_directory[dir] & ~PAGE_USER;
    }

    /* Clone the low 32 MiB 4 KiB page tables as supervisor-only. */
    for (unsigned int table = 0; table < 8u; table++) {
        for (unsigned int page = 0; page < 1024u; page++) {
            unsigned int idx = table * 1024u + page;
            space->low_page_tables[idx] = g_low_page_tables[idx] & ~PAGE_USER;
        }
        space->page_directory[table] = (space->cr3 + (table + 1u) * PAGE_SIZE) |
                                       PAGE_PRESENT | PAGE_WRITE;
    }

    space->next = g_spaces;
    g_spaces = space;
    return space;
}

void paging_destroy_address_space(paging_space_t* space) {
    if (!space) return;
    if (g_active_space == space) {
        paging_switch_address_space((void*)0);
    }
    for (paging_space_t** link = &g_spaces; *link; link = &(*link)->next) {
        if (*link == space) {
            *link = space->next;
            break;
        }
    }

    shm_space_destroyed(space);
    for (unsigned int i = 0; i < 8u * 1024u; i++) {
        unsigned int pte = space->low_page_tables[i];
        if ((pte & PAGE_USER) && !(pte & PAGE_NOT_OWNED)) {
            unsigned int frame = pte & PAGE_MASK;
            if (pmm_owns_page(frame)) {
                pmm_free_page(frame);
            }
        }
    }

    for (unsigned int d = 0; d < EXT_DIR_COUNT; d++) {
        unsigned int* ext = space->ext_tables[d];
        if (!ext) continue;
        for (unsigned int p = 0; p < 1024u; p++) {
            unsigned int pte = ext[p];
            if ((pte & PAGE_USER) && !(pte & PAGE_NOT_OWNED)) {
                unsigned int frame = pte & PAGE_MASK;
                if (pmm_owns_page(frame)) {
                    pmm_free_page(frame);
                }
            }
        }
        if (g_has_pse_window) {
            pmm_free_page((unsigned int)space->ext_allocs[d]);
        } else {
            free(space->ext_allocs[d]);
        }
    }

    if (space->frames) {
        for (unsigned int k = 0; k < 9u; k++) pmm_free_page(space->frames + k * PAGE_SIZE);
    } else {
        free(space->allocation);
    }
    free(space);
}

static unsigned int* paging_get_or_alloc_ext_table(paging_space_t* space, unsigned int directory, int create) {
    if (directory < EXT_DIR_START || directory >= EXT_DIR_START + EXT_DIR_COUNT) return (void*)0;
    unsigned int idx = directory - EXT_DIR_START;
    if (space->ext_tables[idx]) return space->ext_tables[idx];
    if (!create) return (void*)0;

    void* alloc;
    unsigned int* table;
    unsigned int table_address;
    if (g_has_pse_window) {
        table_address = pmm_alloc_page();
        if (!table_address) return (void*)0;
        alloc = (void*)table_address;
        table = (unsigned int*)phys_to_kvirt(table_address);
    } else {
        alloc = kmalloc(PAGE_SIZE * 2u - 1u);
        if (!alloc) return (void*)0;
        table_address = ((unsigned int)alloc + PAGE_SIZE - 1u) & PAGE_MASK;
        table = (unsigned int*)table_address;
    }
    memset(table, 0, PAGE_SIZE);
    space->ext_allocs[idx] = alloc;
    space->ext_tables[idx] = table;
    space->page_directory[directory] = table_address | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
    return table;
}

void paging_switch_address_space(paging_space_t* space) {
    if (!g_paging_ready) return;
    g_active_space = space;
    unsigned int target_cr3 = space ? space->cr3 : (unsigned int)g_page_directory;
    unsigned int current_cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(current_cr3));
    if (current_cr3 != target_cr3) {
        __asm__ volatile("movl %0, %%cr3" : : "r"(target_cr3) : "memory");
    }
}

int paging_alloc_user_range(paging_space_t* space, unsigned int address, unsigned int length) {
    if (!g_paging_ready || !space || length == 0 ||
        address >= USER_VIRT_LIMIT || length > USER_VIRT_LIMIT - address) return -1;

    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > USER_VIRT_LIMIT || end < address) return -1;

    for (unsigned int page_address = first; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;

        if (directory < EXT_DIR_START) {
            unsigned int idx = directory * 1024u + page;
            if (!(space->low_page_tables[idx] & PAGE_USER)) {
                unsigned int frame = pmm_alloc_page();
                if (frame) {
                    space->low_page_tables[idx] = frame | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                } else if (!pmm_owns_page(page_address) &&
                           e820_range_usable(page_address, page_address + PAGE_SIZE)) {
                    /* PMM exhausted (or absent on small machines): fall back to
                     * the identity-mapped frame. Never hand out a frame the PMM
                     * manages (it may belong to another process) or one the
                     * firmware reserved. */
                    space->low_page_tables[idx] = page_address | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
                } else {
                    return -1;
                }
            }
            space->page_directory[directory] |= PAGE_USER;
        } else {
            unsigned int* ext = paging_get_or_alloc_ext_table(space, directory, 1);
            if (!ext) return -1;
            if (!(ext[page] & PAGE_USER)) {
                unsigned int frame = pmm_alloc_page();
                if (!frame) return -1;
                ext[page] = frame | PAGE_PRESENT | PAGE_WRITE | PAGE_USER;
            }
            space->page_directory[directory] |= PAGE_USER;
        }
    }

    if (g_active_space == space) {
        paging_flush_tlb();
    }
    return 0;
}

int paging_free_user_range(paging_space_t* space, unsigned int address, unsigned int length) {
    if (!g_paging_ready || !space || length == 0 ||
        address >= USER_VIRT_LIMIT || length > USER_VIRT_LIMIT - address) return -1;

    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > USER_VIRT_LIMIT || end < address) return -1;

    int shared = 0;
    for (unsigned int page_address = first; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        if (directory < EXT_DIR_START) {
            unsigned int idx = directory * 1024u + page;
            unsigned int pte = space->low_page_tables[idx];
            if (pte & PAGE_USER) {
                unsigned int frame = pte & PAGE_MASK;
                if (!(pte & PAGE_NOT_OWNED) && pmm_owns_page(frame)) {
                    pmm_free_page(frame);
                }
                space->low_page_tables[idx] = page_address | PAGE_PRESENT | PAGE_WRITE;
            }
        } else {
            unsigned int* ext = paging_get_or_alloc_ext_table(space, directory, 0);
            if (!ext) continue;
            unsigned int pte = ext[page];
            if (pte & PAGE_USER) {
                unsigned int frame = pte & PAGE_MASK;
                if (pte & PAGE_SHARED) shared = 1;
                if (!(pte & PAGE_NOT_OWNED) && pmm_owns_page(frame)) {
                    pmm_free_page(frame);
                }
                ext[page] = 0;
            }
        }
    }

    if (g_active_space == space) {
        paging_flush_tlb();
    }
    if (shared) shm_space_unmapped(space, first, end);
    return 0;
}

/* Returns the address of the first user-mapped page in [address, address +
 * length), or 0 when the whole range is unmapped. */
unsigned int paging_first_user_page(paging_space_t* space, unsigned int address, unsigned int length) {
    if (!g_paging_ready || !space || length == 0 ||
        address >= USER_VIRT_LIMIT || length > USER_VIRT_LIMIT - address) return 0;
    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > USER_VIRT_LIMIT || end < address) return 0;
    for (unsigned int page_address = first; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        if (directory < EXT_DIR_START) {
            if (space->low_page_tables[directory * 1024u + page] & PAGE_USER) return page_address;
        } else {
            unsigned int* ext = space->ext_tables[directory - EXT_DIR_START];
            if (!ext) {
                /* Skip the rest of an unpopulated 4 MiB directory. */
                page_address = (directory + 1u) * LARGE_PAGE_SIZE - PAGE_SIZE;
                continue;
            }
            if (ext[page] & PAGE_USER) return page_address;
        }
    }
    return 0;
}

/* Physical address behind `address` in the active address space. */
static int paging_translate(unsigned int address, unsigned int* physical) {
    unsigned int* pd = g_active_space ? g_active_space->page_directory : g_page_directory;
    unsigned int directory = address / LARGE_PAGE_SIZE;
    unsigned int page = (address % LARGE_PAGE_SIZE) / PAGE_SIZE;
    unsigned int pde = pd[directory];
    if (!(pde & PAGE_PRESENT)) return -1;
    if (pde & PAGE_LARGE) {
        *physical = (pde & 0xFFC00000u) | (address & (LARGE_PAGE_SIZE - 1u));
        return 0;
    }
    unsigned int* table;
    if (directory < EXT_DIR_START) {
        table = (g_active_space ? g_active_space->low_page_tables : g_low_page_tables) + directory * 1024u;
    } else if (g_active_space && directory < EXT_DIR_START + EXT_DIR_COUNT &&
               g_active_space->ext_tables[directory - EXT_DIR_START]) {
        table = g_active_space->ext_tables[directory - EXT_DIR_START];
    } else {
        table = (unsigned int*)(pde & PAGE_MASK); /* identity-mapped kernel table */
    }
    unsigned int pte = table[page];
    if (!(pte & PAGE_PRESENT)) return -1;
    *physical = (pte & PAGE_MASK) | (address & (PAGE_SIZE - 1u));
    return 0;
}

int paging_is_identity_range(unsigned int address, unsigned int length) {
    if (!g_paging_ready) return 1;
    if (!length || address > 0xFFFFFFFFu - (length - 1u)) return 0;
    unsigned int end = address + (length - 1u);
    for (unsigned int page = address & PAGE_MASK;; page += PAGE_SIZE) {
        unsigned int physical;
        if (paging_translate(page, &physical) != 0 || physical != page) return 0;
        if (page >= (end & PAGE_MASK)) break;
    }
    return 1;
}

int paging_map_user_device(paging_space_t* space, unsigned int address,
                           unsigned int physical, unsigned int length) {
    if (!g_paging_ready || !space || !length || (address & ~PAGE_MASK) || (physical & ~PAGE_MASK) ||
        address < EXT_DIR_START * LARGE_PAGE_SIZE || address >= USER_VIRT_LIMIT ||
        length > USER_VIRT_LIMIT - address || physical > 0xFFFFFFFFu - (length - 1u)) return -1;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    if (end > USER_VIRT_LIMIT || end < address) return -1;
    if (paging_first_user_page(space, address, end - address)) return -1;
    for (unsigned int page_address = address; page_address < end; page_address += PAGE_SIZE) {
        unsigned int directory = page_address / LARGE_PAGE_SIZE;
        unsigned int page = (page_address % LARGE_PAGE_SIZE) / PAGE_SIZE;
        unsigned int* ext = paging_get_or_alloc_ext_table(space, directory, 1);
        if (!ext) {
            (void)paging_free_user_range(space, address, page_address - address);
            return -1;
        }
        unsigned int frame = physical + (page_address - address);
        ext[page] = frame | PAGE_PRESENT | PAGE_WRITE | PAGE_USER | device_cache_bits(frame) | PAGE_DEVICE;
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}

void paging_revoke_device(unsigned int physical, unsigned int length) {
    if (!g_paging_ready || !length || physical > 0xFFFFFFFFu - (length - 1u)) return;
    unsigned int last = physical + (length - 1u);
    for (paging_space_t* space = g_spaces; space; space = space->next) {
        for (unsigned int d = 0; d < EXT_DIR_COUNT; d++) {
            unsigned int* ext = space->ext_tables[d];
            if (!ext) continue;
            for (unsigned int p = 0; p < 1024u; p++) {
                unsigned int pte = ext[p];
                if ((pte & PAGE_DEVICE) && (pte & PAGE_MASK) >= physical && (pte & PAGE_MASK) <= last)
                    ext[p] = 0;
            }
        }
    }
    paging_flush_tlb();
}

paging_space_t* paging_get_active_address_space(void) {
    return g_active_space;
}

paging_space_t* paging_clone_address_space(paging_space_t* src) {
    if (!g_paging_ready || !src) return (void*)0;
    paging_space_t* dst = paging_create_address_space();
    if (!dst) return (void*)0;

    for (unsigned int dir = 0; dir < EXT_DIR_START; dir++) {
        if (!(src->page_directory[dir] & PAGE_USER)) continue;
        dst->page_directory[dir] |= PAGE_USER;
        for (unsigned int page = 0; page < 1024u; page++) {
            unsigned int idx = dir * 1024u + page;
            unsigned int pte = src->low_page_tables[idx];
            if (!(pte & PAGE_USER)) continue;
            unsigned int src_frame = pte & PAGE_MASK;
            unsigned int dst_frame = pmm_alloc_page();
            if (!dst_frame) {
                paging_destroy_address_space(dst);
                return (void*)0;
            }
            memcpy(phys_to_kvirt(dst_frame), phys_to_kvirt(src_frame), PAGE_SIZE);
            dst->low_page_tables[idx] = dst_frame | (pte & ~PAGE_MASK);
        }
    }

    for (unsigned int d = 0; d < EXT_DIR_COUNT; d++) {
        unsigned int* src_ext = src->ext_tables[d];
        if (!src_ext) continue;
        unsigned int* dst_ext = paging_get_or_alloc_ext_table(dst, EXT_DIR_START + d, 1);
        if (!dst_ext) {
            paging_destroy_address_space(dst);
            return (void*)0;
        }
        for (unsigned int page = 0; page < 1024u; page++) {
            unsigned int pte = src_ext[page];
            if (!(pte & PAGE_USER)) continue;
            if (pte & PAGE_NOT_OWNED) {
                dst_ext[page] = pte;   /* device and shared memory are shared, not copied */
                continue;
            }
            unsigned int src_frame = pte & PAGE_MASK;
            unsigned int dst_frame = pmm_alloc_page();
            if (!dst_frame) {
                paging_destroy_address_space(dst);
                return (void*)0;
            }
            memcpy(phys_to_kvirt(dst_frame), phys_to_kvirt(src_frame), PAGE_SIZE);
            dst_ext[page] = dst_frame | (pte & ~PAGE_MASK);
        }
    }
    if (shm_space_cloned(src, dst) != 0) {
        paging_destroy_address_space(dst);
        return (void*)0;
    }
    return dst;
}

unsigned int paging_alloc_frame(void) {
    if (!g_paging_ready) return 0;
    unsigned int frame = pmm_alloc_page();
    if (frame) memset(phys_to_kvirt(frame), 0, PAGE_SIZE);
    return frame;
}

void paging_free_frame(unsigned int frame) {
    if (frame && pmm_owns_page(frame)) pmm_free_page(frame);
}

void* paging_frame_pointer(unsigned int frame) {
    return phys_to_kvirt(frame);
}

int paging_map_user_frames(paging_space_t* space, unsigned int address,
                           const unsigned int* frames, unsigned int count, int writable) {
    if (!g_paging_ready || !space || !count || (address & ~PAGE_MASK) ||
        address < EXT_DIR_START * LARGE_PAGE_SIZE || address >= USER_VIRT_LIMIT ||
        count > (USER_VIRT_LIMIT - address) / PAGE_SIZE) return -1;
    if (paging_first_user_page(space, address, count * PAGE_SIZE)) return -1;
    for (unsigned int i = 0; i < count; i++) {
        unsigned int page_address = address + i * PAGE_SIZE;
        unsigned int* ext = paging_get_or_alloc_ext_table(space, page_address / LARGE_PAGE_SIZE, 1);
        if (!ext) {
            if (i) (void)paging_free_user_range(space, address, i * PAGE_SIZE);
            return -1;
        }
        ext[(page_address % LARGE_PAGE_SIZE) / PAGE_SIZE] =
            frames[i] | PAGE_PRESENT | PAGE_USER | PAGE_SHARED | (writable ? PAGE_WRITE : 0u);
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}
