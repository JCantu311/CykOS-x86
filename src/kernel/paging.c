#include "paging.h"
#include "heap.h"
#include "cykastd.h"
#include "e820.h"
#include "shm.h"

/* PAE paging: 64-bit entries, up to 64 GiB of physical memory, NX.
 *
 * Virtual layout (every address space):
 *   0x00000000-0x01FFFFFF  identity map of the low 32 MiB (kernel image,
 *                          heap, stacks, DMA buffers) in 4 KiB pages; each
 *                          space has its own copy of these 16 tables so
 *                          low-linked apps can own pages there
 *   0x02000000-0xBFFFFFFF  user space (PD0 from entry 16, PD1, PD2)
 *   0xC0000000-0xEFFFFFFF  window onto physical 0-768 MiB ("lowmem"),
 *                          2 MiB pages; page tables live here
 *   0xF0000000-0xFF7FFFFF  device registers (paging_ioremap)
 *   0xFF800000-0xFF9FFFFF  temporary mappings of frames above lowmem
 * PD3 (0xC0000000 and up) is one table shared by every space. */

typedef unsigned long long u64;
typedef u64 pte_t;

#define PAGE_SIZE 4096u
#define PAGE_MASK 0xFFFFF000u
#define LARGE_SIZE 0x200000u

#define PTE_P      0x001ull
#define PTE_RW     0x002ull
#define PTE_US     0x004ull
#define PTE_PWT    0x008ull
#define PTE_PCD    0x010ull
#define PTE_PS     0x080ull
#define PTE_DEVICE 0x200ull /* OS-available bit: device memory, not owned by the PMM */
#define PTE_SHARED 0x400ull /* OS-available bit: shared memory frame, owned by shm.c */
#define PTE_NOT_OWNED (PTE_DEVICE | PTE_SHARED)   /* frames a space must not free or copy */
#define PTE_NX     0x8000000000000000ull
#define PTE_ADDR   0x000FFFFFFFFFF000ull

#define LOW_LIMIT       0x02000000u   /* per-space 4 KiB tables over the identity map */
#define LOW_TABLES      16u
#define USER_VIRT_LIMIT 0xC0000000u   /* 3 GiB of user virtual address space */
#define KERNEL_BASE     0xC0000000u
#define LOWMEM_MAX      0x30000000u   /* 768 MiB window */
#define IOREMAP_BASE    0xF0000000u
#define IOREMAP_END     0xFF800000u
#define KMAP_BASE       0xFF800000u
#define KMAP_SLOTS      2u

#define PMM_MAX_PFN     0x01000000u   /* 64 GiB */

struct paging_space {
    u64 pdpt[4];               /* first member: the allocation aligns it to 32 bytes */
    unsigned int cr3;
    void* allocation;
    struct paging_space* next;  /* every live address space (g_spaces) */
};

static u64 g_kernel_pdpt[4] __attribute__((aligned(32)));
static int g_paging_ready;
static paging_space_t* g_active_space;
static paging_space_t* g_spaces;
static u64 g_nx;                /* PTE_NX when the CPU supports it */
static unsigned int g_phys_bits = 36;   /* physical address width (CPUID) */
static unsigned int g_lowmem_end;
static unsigned int g_kmap_table;   /* physical */
static unsigned int g_ioremap_next = IOREMAP_BASE;

/* Physical page allocator: a bitmap over every frame below the top of RAM.
 * Lowmem frames (reachable through the window) hold page tables and kernel
 * objects and are handed out from the top down; user frames come from
 * above lowmem first, then from lowmem bottom-up. */
static unsigned int g_pmm_bitmap;   /* physical address */
static unsigned int g_pmm_base_pfn, g_pmm_low_pfn, g_pmm_end_pfn;
static unsigned int g_pmm_total, g_pmm_free;
static unsigned int g_hint_high, g_hint_low, g_hint_kernel;

/* Write-combining through the PAT: entry 1 (PWT set, PCD clear) is WC
 * instead of write-through. Pages in [g_wc_base, g_wc_end) - the
 * framebuffer the display driver registers - are mapped with it; other
 * device memory stays uncached. */
static int g_pat_wc;
static unsigned int g_wc_base, g_wc_end;

#define IOREMAP_RECORDS 32u
static struct { u64 phys; unsigned int size, virt; } g_ioremaps[IOREMAP_RECORDS];

#define MULTIBOOT_DISK_INFO  0x04E0u   /* magic, address, bytes (uefi_entry.asm) */
#define MULTIBOOT_DISK_MAGIC 0x554B5943u

static inline void* phys_to_kvirt(unsigned int phys) {
    return (void*)(g_paging_ready ? KERNEL_BASE + phys : phys);
}

static inline pte_t* table_of(pte_t entry) {
    return (pte_t*)phys_to_kvirt((unsigned int)(entry & PTE_ADDR));
}

static inline unsigned int pte_pfn(pte_t entry) {
    return (unsigned int)((entry & PTE_ADDR) >> 12);
}

/* Entries change with the low half cleared first, so the CPU never sees a
 * present entry with half of its address. */
static inline void pte_set(pte_t* entry, pte_t value) {
    volatile unsigned int* half = (volatile unsigned int*)entry;
    half[0] = 0;
    half[1] = (unsigned int)(value >> 32);
    half[0] = (unsigned int)value;
}

static inline void invlpg(unsigned int address) {
    __asm__ volatile("invlpg (%0)" : : "r"(address) : "memory");
}

static void paging_flush_tlb(void) {
    unsigned int cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("movl %0, %%cr3" : : "r"(cr3) : "memory");
}

static inline unsigned int irq_save(void) {
    unsigned int flags;
    __asm__ volatile("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(unsigned int flags) {
    if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}

/* An enabled, non-empty memory map entry as [start, end), clipped to 64 GiB. */
static int e820_get(unsigned int i, u64* start, u64* end) {
    const e820_entry_t* entry = &e820_entries()[i];
    if (!(entry->attributes & 1u)) return 0;
    u64 s = ((u64)entry->base_high << 32) | entry->base_low;
    u64 len = ((u64)entry->length_high << 32) | entry->length_low;
    u64 limit = (u64)PMM_MAX_PFN << 12;
    if (!len || s >= limit) return 0;
    u64 e = len > limit - s ? limit : s + len;
    *start = s;
    *end = e;
    return 1;
}

/* ---- physical page allocator ---- */

static inline unsigned int* pmm_words(void) {
    return (unsigned int*)phys_to_kvirt(g_pmm_bitmap);
}

static inline int pmm_used(unsigned int pfn) {
    return (pmm_words()[pfn >> 5] >> (pfn & 31u)) & 1u;
}

static void pmm_set(unsigned int pfn, int used) {
    unsigned int* word = &pmm_words()[pfn >> 5];
    unsigned int bit = 1u << (pfn & 31u);
    if (used && !(*word & bit)) { *word |= bit; g_pmm_free--; }
    else if (!used && (*word & bit)) { *word &= ~bit; g_pmm_free++; }
}

/* Marks the frames of [start, end) used or free. A used mark covers every
 * frame the range touches; a free mark only whole frames inside it. */
static void pmm_mark_range(u64 start, u64 end, int used) {
    if (!g_pmm_end_pfn || end <= start) return;
    u64 first = used ? start >> 12 : (start + PAGE_SIZE - 1u) >> 12;
    u64 last = used ? (end + PAGE_SIZE - 1u) >> 12 : end >> 12;   /* exclusive */
    if (first < g_pmm_base_pfn) first = g_pmm_base_pfn;
    if (last > g_pmm_end_pfn) last = g_pmm_end_pfn;
    for (unsigned int pfn = (unsigned int)first; pfn < (unsigned int)last && first < last; pfn++)
        pmm_set(pfn, used);
}

static int pmm_owns(unsigned int pfn) {
    return pfn >= g_pmm_base_pfn && pfn < g_pmm_end_pfn;
}

void paging_reserve_physical(unsigned int start, unsigned int length) {
    if (length) pmm_mark_range(start, (u64)start + length, 1);
}

void paging_release_physical(unsigned int start, unsigned int length) {
    if (!length) return;
    u64 end = (u64)start + length;
    unsigned int count = e820_count();
    if (count == 0) {
        pmm_mark_range(start, end, 0);
        return;
    }
    /* Free only what the memory map calls usable, as pmm_init did. */
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned int i = 0; i < count; i++) {
            u64 s, e;
            int usable = e820_entries()[i].type == E820_TYPE_USABLE;
            if (usable != (pass == 0) || !e820_get(i, &s, &e)) continue;
            if (s < start) s = start;
            if (e > end) e = end;
            pmm_mark_range(s, e, !usable);
        }
    }
}

static int pmm_init(void) {
    unsigned int count = e820_count();
    u64 top = 0;
    for (unsigned int i = 0; i < count; i++) {
        u64 s, e;
        if (e820_entries()[i].type == E820_TYPE_USABLE && e820_get(i, &s, &e) && e > top) top = e;
    }
    if (count == 0) top = heap_get_usable_memory_end();
    unsigned int base;
    if (top > 0x03000000u) base = 0x03000000u;        /* above the low 32 MiB and the live RAM disk */
    else if (top > 0x01800000u) base = 0x01800000u;   /* small machines */
    else return -1;
    g_pmm_end_pfn = (unsigned int)(top >> 12);
    g_pmm_base_pfn = base >> 12;
    unsigned int low = top < LOWMEM_MAX ? (unsigned int)top : LOWMEM_MAX;
    g_lowmem_end = (low + LARGE_SIZE - 1u) & ~(LARGE_SIZE - 1u);
    if (g_lowmem_end > LOWMEM_MAX) g_lowmem_end = LOWMEM_MAX;
    g_pmm_low_pfn = g_lowmem_end >> 12;
    if (g_pmm_low_pfn > g_pmm_end_pfn) g_pmm_low_pfn = g_pmm_end_pfn;

    /* The bitmap goes at the top of the highest usable lowmem range, away
     * from the live RAM disk that starts at 32 MiB. */
    unsigned int bytes = ((g_pmm_end_pfn + 31u) >> 5) << 2;
    unsigned int size = (bytes + PAGE_SIZE - 1u) & PAGE_MASK;
    unsigned int best = 0;
    for (unsigned int i = 0; i < count; i++) {
        u64 s, e;
        if (e820_entries()[i].type != E820_TYPE_USABLE || !e820_get(i, &s, &e)) continue;
        if (e > ((u64)g_pmm_low_pfn << 12)) e = (u64)g_pmm_low_pfn << 12;
        if (s < base) s = base;
        if (e <= s || e - s < size) continue;
        unsigned int at = ((unsigned int)e - size) & PAGE_MASK;
        if (at >= s && at > best) best = at;
    }
    if (count == 0 && (u64)g_pmm_low_pfn * PAGE_SIZE - base >= size)
        best = ((g_pmm_low_pfn << 12) - size) & PAGE_MASK;
    if (!best) {
        g_pmm_end_pfn = 0;
        return -1;
    }
    g_pmm_bitmap = best;

    /* Hand out only frames the memory map calls usable: start with every
     * frame taken, free the usable entries, then take back any frame a
     * reserved entry overlaps (firmware maps may overlap). */
    memset(pmm_words(), 0xFF, bytes);
    g_pmm_free = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned int i = 0; i < count; i++) {
            u64 s, e;
            int usable = e820_entries()[i].type == E820_TYPE_USABLE;
            if (usable != (pass == 0) || !e820_get(i, &s, &e)) continue;
            pmm_mark_range(s, e, !usable);
        }
    }
    if (count == 0) pmm_mark_range(base, top, 0);
    pmm_mark_range(best, (u64)best + size, 1);
    /* The live session's disk image, until ext2 has copied it. */
    volatile unsigned int* module = (volatile unsigned int*)MULTIBOOT_DISK_INFO;
    if (module[0] == MULTIBOOT_DISK_MAGIC)
        pmm_mark_range(module[1], (u64)module[1] + module[2], 1);
    g_pmm_total = g_pmm_free;
    g_hint_high = g_pmm_low_pfn;
    g_hint_low = g_pmm_base_pfn;
    g_hint_kernel = g_pmm_low_pfn - 1u;
    return 0;
}

/* First free frame in [from, to), or 0. */
static unsigned int pmm_scan_up(unsigned int from, unsigned int to) {
    unsigned int* words = pmm_words();
    for (unsigned int pfn = from; pfn < to;) {
        if (!(pfn & 31u) && words[pfn >> 5] == 0xFFFFFFFFu) { pfn += 32u; continue; }
        if (!((words[pfn >> 5] >> (pfn & 31u)) & 1u)) return pfn;
        pfn++;
    }
    return 0;
}

/* Highest free frame in [to, from], or 0. */
static unsigned int pmm_scan_down(unsigned int from, unsigned int to) {
    unsigned int* words = pmm_words();
    for (unsigned int pfn = from; pfn >= to && pfn;) {
        if ((pfn & 31u) == 31u && words[pfn >> 5] == 0xFFFFFFFFu) {
            if (pfn < 32u) break;
            pfn -= 32u;
            continue;
        }
        if (!((words[pfn >> 5] >> (pfn & 31u)) & 1u)) return pfn;
        pfn--;
    }
    return 0;
}

static void kmap_set(unsigned int slot, unsigned int pfn);

static void frame_zero(unsigned int pfn) {
    if (pfn < g_pmm_low_pfn || !g_paging_ready) {
        memset(phys_to_kvirt(pfn << 12), 0, PAGE_SIZE);
        return;
    }
    unsigned int flags = irq_save();
    kmap_set(0, pfn);
    memset((void*)KMAP_BASE, 0, PAGE_SIZE);
    irq_restore(flags);
}

static void frame_copy(unsigned int dst, unsigned int src) {
    unsigned int flags = irq_save();
    void* d = dst < g_pmm_low_pfn ? phys_to_kvirt(dst << 12) : (kmap_set(0, dst), (void*)KMAP_BASE);
    const void* s = src < g_pmm_low_pfn ? phys_to_kvirt(src << 12)
                                        : (kmap_set(1, src), (void*)(KMAP_BASE + PAGE_SIZE));
    memcpy(d, s, PAGE_SIZE);
    irq_restore(flags);
}

/* A zeroed lowmem frame for page tables and kernel objects, or 0. */
static unsigned int pmm_alloc_kernel(void) {
    if (!g_pmm_end_pfn) return 0;
    unsigned int top = g_pmm_low_pfn - 1u;
    unsigned int pfn = pmm_scan_down(g_hint_kernel, g_pmm_base_pfn);
    if (!pfn && g_hint_kernel < top) pfn = pmm_scan_down(top, g_hint_kernel);
    if (!pfn) return 0;
    pmm_set(pfn, 1);
    g_hint_kernel = pfn > g_pmm_base_pfn ? pfn - 1u : top;
    frame_zero(pfn);
    return pfn;
}

/* A zeroed frame for user memory, from above lowmem when there is any. */
static unsigned int pmm_alloc_user(void) {
    if (!g_pmm_end_pfn) return 0;
    unsigned int pfn = 0;
    if (g_pmm_end_pfn > g_pmm_low_pfn) {
        pfn = pmm_scan_up(g_hint_high, g_pmm_end_pfn);
        if (!pfn && g_hint_high > g_pmm_low_pfn) pfn = pmm_scan_up(g_pmm_low_pfn, g_hint_high);
        if (pfn) g_hint_high = pfn + 1u;
    }
    if (!pfn) {
        pfn = pmm_scan_up(g_hint_low, g_pmm_low_pfn);
        if (!pfn && g_hint_low > g_pmm_base_pfn) pfn = pmm_scan_up(g_pmm_base_pfn, g_hint_low);
        if (!pfn) return 0;
        g_hint_low = pfn + 1u;
    }
    pmm_set(pfn, 1);
    frame_zero(pfn);
    return pfn;
}

static void pmm_free(unsigned int pfn) {
    if (!pmm_owns(pfn) || !pmm_used(pfn)) return;
    pmm_set(pfn, 0);
    if (pfn >= g_pmm_low_pfn) {
        if (pfn < g_hint_high) g_hint_high = pfn;
    } else {
        if (pfn < g_hint_low) g_hint_low = pfn;
        if (pfn > g_hint_kernel) g_hint_kernel = pfn;
    }
}

/* ---- page table access ---- */

static void kmap_set(unsigned int slot, unsigned int pfn) {
    pte_t* table = (pte_t*)phys_to_kvirt(g_kmap_table);
    pte_set(&table[slot], ((u64)pfn << 12) | PTE_P | PTE_RW | g_nx);
    invlpg(KMAP_BASE + slot * PAGE_SIZE);
}

static const u64* space_pdpt(const paging_space_t* space) {
    return space ? space->pdpt : g_kernel_pdpt;
}

/* The page table entry for `address`, creating its table when asked; 0 when
 * there is none (or a 2 MiB page maps it). */
static pte_t* pte_lookup(const paging_space_t* space, unsigned int address, int create) {
    u64 pdpte = space_pdpt(space)[address >> 30];
    if (!(pdpte & PTE_P)) return (pte_t*)0;
    pte_t* pde = &table_of(pdpte)[(address >> 21) & 511u];
    if (!(*pde & PTE_P)) {
        if (!create) return (pte_t*)0;
        unsigned int pfn = pmm_alloc_kernel();
        if (!pfn) return (pte_t*)0;
        pte_set(pde, ((u64)pfn << 12) | PTE_P | PTE_RW | (address < USER_VIRT_LIMIT ? PTE_US : 0));
    }
    if (*pde & PTE_PS) return (pte_t*)0;
    return &table_of(*pde)[(address >> 12) & 511u];
}

/* Makes PAT entry 1 write-combining when the CPU has a PAT. Nothing maps
 * PWT without PCD before this, so no page changes type under it. */
static void paging_init_pat(void) {
    unsigned int lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x277u));
    lo = (lo & ~0x0000FF00u) | 0x00000100u;   /* PA1 = WC (01) */
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(0x277u) : "memory");
    __asm__ volatile("wbinvd" ::: "memory");
    g_pat_wc = 1;
}

/* Cache bits for a device page: WC inside the registered range. */
static pte_t device_cache_bits(u64 physical) {
    if (g_pat_wc && physical >= g_wc_base && physical < g_wc_end) return PTE_PWT;
    return PTE_PWT | PTE_PCD;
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

    unsigned int eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 6))) return -1;   /* no PAE */
    int has_pat = (edx & (1u << 16)) != 0;
    unsigned int max_extended = 0x80000000u;
    __asm__ volatile("cpuid" : "+a"(max_extended), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (max_extended >= 0x80000001u) {
        eax = 0x80000001u;
        __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
        if (edx & (1u << 20)) g_nx = PTE_NX;
    }
    if (max_extended >= 0x80000008u) {
        unsigned int bits = 0x80000008u;
        __asm__ volatile("cpuid" : "+a"(bits), "=b"(ebx), "=c"(ecx), "=d"(edx));
        bits &= 0xFFu;
        if (bits >= 36u && bits <= 52u) g_phys_bits = bits;
    }

    /* Paging is off: the tables are built through physical addresses. */
    if (pmm_init() != 0) return -1;
    unsigned int pd0 = pmm_alloc_kernel(), pd3 = pmm_alloc_kernel();
    g_kmap_table = pmm_alloc_kernel() << 12;
    if (!pd0 || !pd3 || !g_kmap_table) return -1;
    pte_t* kernel_pd = (pte_t*)(pd3 << 12);
    for (unsigned int i = 0; i < g_lowmem_end / LARGE_SIZE; i++)
        kernel_pd[i] = (u64)(i * LARGE_SIZE) | PTE_P | PTE_RW | PTE_PS | g_nx;
    kernel_pd[(KMAP_BASE - KERNEL_BASE) >> 21] = (u64)g_kmap_table | PTE_P | PTE_RW;

    pte_t* low_pd = (pte_t*)(pd0 << 12);
    for (unsigned int t = 0; t < LOW_TABLES; t++) {
        unsigned int table_pfn = pmm_alloc_kernel();
        if (!table_pfn) return -1;
        pte_t* table = (pte_t*)(table_pfn << 12);
        for (unsigned int page = 0; page < 512u; page++)
            table[page] = (u64)(t * LARGE_SIZE + page * PAGE_SIZE) | PTE_P | PTE_RW;
        low_pd[t] = ((u64)table_pfn << 12) | PTE_P | PTE_RW | PTE_US;
    }
    g_kernel_pdpt[0] = ((u64)pd0 << 12) | PTE_P;
    g_kernel_pdpt[3] = ((u64)pd3 << 12) | PTE_P;

    if (has_pat) paging_init_pat();
    __asm__ volatile("movl %0, %%cr3" : : "r"((unsigned int)g_kernel_pdpt) : "memory");
    unsigned int cr4;
    __asm__ volatile("movl %%cr4, %0" : "=r"(cr4));
    cr4 |= 1u << 5;   /* PAE */
    __asm__ volatile("movl %0, %%cr4" : : "r"(cr4) : "memory");
    if (g_nx) {
        unsigned int lo, hi;
        __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
        lo |= 1u << 11;   /* EFER.NXE */
        __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(0xC0000080u) : "memory");
    }
    unsigned int cr0;
    __asm__ volatile("movl %%cr0, %0" : "=r"(cr0));
    cr0 |= (1u << 31) | (1u << 16); /* PG and supervisor write protection. */
    __asm__ volatile("movl %0, %%cr0" : : "r"(cr0) : "memory");
    g_active_space = (void*)0;
    g_paging_ready = 1;
    return 0;
}

/* Maps device registers (or a framebuffer) uncached - write-combining inside
 * the paging_set_write_combining range - and returns their kernel address.
 * Asking again for a range already mapped returns the same address. */
void* paging_ioremap(unsigned long long physical, unsigned int length) {
    if (!g_paging_ready || !length || (physical >> g_phys_bits) ||
        ((physical + (length - 1u)) >> g_phys_bits)) return (void*)0;
    u64 first = physical & ~(u64)(PAGE_SIZE - 1u);
    u64 last = (physical + (length - 1u)) & ~(u64)(PAGE_SIZE - 1u);
    unsigned int virt = 0;
    for (unsigned int i = 0; i < IOREMAP_RECORDS && !virt; i++) {
        if (g_ioremaps[i].size && first >= g_ioremaps[i].phys &&
            last - g_ioremaps[i].phys < g_ioremaps[i].size)
            virt = g_ioremaps[i].virt + (unsigned int)(first - g_ioremaps[i].phys);
    }
    if (!virt) {
        unsigned int size = (unsigned int)(last - first) + PAGE_SIZE;
        if (size > IOREMAP_END - g_ioremap_next) return (void*)0;
        virt = g_ioremap_next;
        /* A guard page after each mapping. */
        g_ioremap_next = IOREMAP_END - g_ioremap_next - size > PAGE_SIZE ?
                         g_ioremap_next + size + PAGE_SIZE : IOREMAP_END;
        for (unsigned int i = 0; i < IOREMAP_RECORDS; i++) {
            if (g_ioremaps[i].size) continue;
            g_ioremaps[i].phys = first;
            g_ioremaps[i].size = size;
            g_ioremaps[i].virt = virt;
            break;
        }
    }
    unsigned int v = virt;
    for (u64 address = first;; address += PAGE_SIZE, v += PAGE_SIZE) {
        pte_t* pte = pte_lookup((void*)0, v, 1);
        if (!pte) return (void*)0;
        pte_set(pte, address | PTE_P | PTE_RW | device_cache_bits(address) | g_nx);
        invlpg(v);
        if (address == last) break;
    }
    return (void*)(virt + ((unsigned int)physical & ~PAGE_MASK));
}

void* paging_lowmem_pointer(unsigned int physical, unsigned int length) {
    if (!g_paging_ready || physical >= g_lowmem_end || length > g_lowmem_end - physical) return (void*)0;
    return phys_to_kvirt(physical);
}

/* memmove between physical ranges below 4 GiB. */
int paging_copy_physical(unsigned int destination, unsigned int source, unsigned int length) {
    if (!g_paging_ready || destination > 0xFFFFFFFFu - length || source > 0xFFFFFFFFu - length)
        return -1;
    void* d = paging_lowmem_pointer(destination, length);
    void* s = paging_lowmem_pointer(source, length);
    if (d && s) {
        memmove(d, s, length);
        return 0;
    }
    /* Page-sized pieces through the temporary mappings; from the end when
     * the destination overlaps the source from above. */
    int backward = destination > source;
    unsigned int done = 0;
    while (done < length) {
        unsigned int left = length - done;
        unsigned int dst = backward ? destination + left : destination + done;
        unsigned int src = backward ? source + left : source + done;
        unsigned int chunk;
        if (backward) {
            unsigned int d_room = (dst & ~PAGE_MASK) ? (dst & ~PAGE_MASK) : PAGE_SIZE;
            unsigned int s_room = (src & ~PAGE_MASK) ? (src & ~PAGE_MASK) : PAGE_SIZE;
            chunk = d_room < s_room ? d_room : s_room;
            if (chunk > left) chunk = left;
            dst -= chunk;
            src -= chunk;
        } else {
            unsigned int d_room = PAGE_SIZE - (dst & ~PAGE_MASK);
            unsigned int s_room = PAGE_SIZE - (src & ~PAGE_MASK);
            chunk = d_room < s_room ? d_room : s_room;
            if (chunk > left) chunk = left;
        }
        unsigned int flags = irq_save();
        kmap_set(0, dst >> 12);
        kmap_set(1, src >> 12);
        memmove((void*)(KMAP_BASE + (dst & ~PAGE_MASK)),
                (const void*)(KMAP_BASE + PAGE_SIZE + (src & ~PAGE_MASK)), chunk);
        irq_restore(flags);
        done += chunk;
    }
    return 0;
}

/* ---- user mappings ---- */

static inline pte_t* low_pte(const paging_space_t* space, unsigned int address) {
    pte_t pde = table_of(space_pdpt(space)[0])[address >> 21];
    return &table_of(pde)[(address >> 12) & 511u];
}

/* The entry for a user page; tables above 32 MiB exist only when created. */
static pte_t* user_pte(const paging_space_t* space, unsigned int address, int create) {
    if (address < LOW_LIMIT) return low_pte(space, address);
    return pte_lookup(space, address, create);
}

int paging_set_user_range(unsigned int address, unsigned int length, int user) {
    if (!g_paging_ready || length == 0 || address >= LOW_LIMIT ||
        length > LOW_LIMIT - address) return -1;
    unsigned int first = address & PAGE_MASK;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = low_pte(g_active_space, page);
        if (user) *pte |= PTE_US;
        else *pte &= ~PTE_US;
    }
    paging_flush_tlb();
    return 0;
}

static int paging_user_span(unsigned int address, unsigned int length,
                            unsigned int* first, unsigned int* end) {
    if (!g_paging_ready || length == 0 || address >= USER_VIRT_LIMIT ||
        length > USER_VIRT_LIMIT - address) return -1;
    *first = address & PAGE_MASK;
    *end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    return *end > USER_VIRT_LIMIT || *end < address ? -1 : 0;
}

/* The page after the 2 MiB table that `address` lies in, less one page, so
 * a loop's increment lands on the next table. */
static inline unsigned int skip_table(unsigned int address) {
    return (address | (LARGE_SIZE - 1u)) & PAGE_MASK;
}

int paging_user_range_valid(unsigned int address, unsigned int length) {
    unsigned int first, end;
    if (paging_user_span(address, length, &first, &end) != 0) return 0;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(g_active_space, page, 0);
        /* PROT_NONE pages stay mapped but are not present. */
        if (!pte || (*pte & (PTE_US | PTE_P)) != (PTE_US | PTE_P)) return 0;
    }
    return 1;
}

int paging_user_range_writable(unsigned int address, unsigned int length) {
    const pte_t need = PTE_US | PTE_P | PTE_RW;
    unsigned int first, end;
    if (paging_user_span(address, length, &first, &end) != 0) return 0;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(g_active_space, page, 0);
        if (!pte || (*pte & need) != need) return 0;
    }
    return 1;
}

/* Frees the user frames and page tables of a space. */
static void space_release(paging_space_t* space) {
    for (unsigned int i = 0; i < 3u; i++) {
        if (!(space->pdpt[i] & PTE_P)) continue;
        pte_t* pd = table_of(space->pdpt[i]);
        for (unsigned int d = 0; d < 512u; d++) {
            pte_t pde = pd[d];
            if (!(pde & PTE_P) || (pde & PTE_PS)) continue;
            pte_t* table = table_of(pde);
            for (unsigned int p = 0; p < 512u; p++) {
                pte_t pte = table[p];
                if ((pte & PTE_US) && !(pte & PTE_NOT_OWNED)) pmm_free(pte_pfn(pte));
            }
            pmm_free(pte_pfn(pde));
        }
        pmm_free(pte_pfn(space->pdpt[i]));
        space->pdpt[i] = 0;
    }
}

paging_space_t* paging_create_address_space(void) {
    if (!g_paging_ready) return (void*)0;
    void* allocation = kmalloc(sizeof(paging_space_t) + 31u);
    if (!allocation) return (void*)0;
    paging_space_t* space = (paging_space_t*)(((unsigned int)allocation + 31u) & ~31u);
    memset(space, 0, sizeof(*space));
    space->allocation = allocation;
    for (unsigned int i = 0; i < 3u; i++) {
        unsigned int pfn = pmm_alloc_kernel();
        if (!pfn) goto fail;
        space->pdpt[i] = ((u64)pfn << 12) | PTE_P;
    }
    space->pdpt[3] = g_kernel_pdpt[3];

    /* The low 32 MiB: copies of the kernel's tables, supervisor-only. */
    pte_t* pd = table_of(space->pdpt[0]);
    pte_t* kernel_pd = table_of(g_kernel_pdpt[0]);
    for (unsigned int t = 0; t < LOW_TABLES; t++) {
        unsigned int pfn = pmm_alloc_kernel();
        if (!pfn) goto fail;
        pte_t* table = (pte_t*)phys_to_kvirt(pfn << 12);
        pte_t* source = table_of(kernel_pd[t]);
        for (unsigned int p = 0; p < 512u; p++) table[p] = source[p] & ~PTE_US;
        pd[t] = ((u64)pfn << 12) | PTE_P | PTE_RW | PTE_US;
    }
    space->cr3 = (unsigned int)space->pdpt;
    space->next = g_spaces;
    g_spaces = space;
    return space;
fail:
    space_release(space);
    free(allocation);
    return (void*)0;
}

void paging_destroy_address_space(paging_space_t* space) {
    if (!space) return;
    if (g_active_space == space) paging_switch_address_space((void*)0);
    for (paging_space_t** link = &g_spaces; *link; link = &(*link)->next) {
        if (*link == space) {
            *link = space->next;
            break;
        }
    }
    shm_space_destroyed(space);
    space_release(space);
    free(space->allocation);
}

void paging_switch_address_space(paging_space_t* space) {
    if (!g_paging_ready) return;
    g_active_space = space;
    unsigned int target_cr3 = space ? space->cr3 : (unsigned int)g_kernel_pdpt;
    unsigned int current_cr3;
    __asm__ volatile("movl %%cr3, %0" : "=r"(current_cr3));
    if (current_cr3 != target_cr3) __asm__ volatile("movl %0, %%cr3" : : "r"(target_cr3) : "memory");
}

paging_space_t* paging_get_active_address_space(void) {
    return g_active_space;
}

int paging_alloc_user_range(paging_space_t* space, unsigned int address, unsigned int length) {
    unsigned int first, end;
    if (!space || paging_user_span(address, length, &first, &end) != 0) return -1;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 1);
        if (!pte) return -1;
        if (*pte & PTE_US) continue;
        unsigned int pfn = pmm_alloc_user();
        if (pfn) {
            pte_set(pte, ((u64)pfn << 12) | PTE_P | PTE_RW | PTE_US);
        } else if (page < LOW_LIMIT && !pmm_owns(page >> 12) &&
                   e820_range_usable(page, page + PAGE_SIZE)) {
            /* PMM exhausted (or absent on small machines): fall back to
             * the identity-mapped frame. Never hand out a frame the PMM
             * manages (it may belong to another process) or one the
             * firmware reserved. */
            pte_set(pte, (u64)page | PTE_P | PTE_RW | PTE_US);
        } else {
            return -1;
        }
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}

int paging_free_user_range(paging_space_t* space, unsigned int address, unsigned int length) {
    unsigned int first, end;
    if (!space || paging_user_span(address, length, &first, &end) != 0) return -1;
    int shared = 0;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 0);
        if (!pte) {
            page = skip_table(page);
            continue;
        }
        pte_t entry = *pte;
        if (!(entry & PTE_US)) continue;
        if (entry & PTE_SHARED) shared = 1;
        if (!(entry & PTE_NOT_OWNED)) pmm_free(pte_pfn(entry));
        pte_set(pte, page < LOW_LIMIT ? ((u64)page | PTE_P | PTE_RW) : 0);
    }
    if (g_active_space == space) paging_flush_tlb();
    if (shared) shm_space_unmapped(space, first, end);
    return 0;
}

/* Pages of physical memory available to processes, and how many are free. */
void paging_memory_pages(unsigned int* total, unsigned int* free_pages) {
    *total = g_pmm_total;
    *free_pages = g_pmm_free;
}

/* mprotect: user pages become inaccessible (not present, frame kept),
 * read-only or writable, and executable or not (when the CPU has NX).
 * Every page in the range must be mapped. */
int paging_protect_user_range(paging_space_t* space, unsigned int address,
                              unsigned int length, int readable, int writable, int executable) {
    unsigned int first, end;
    if (!space || (address & ~PAGE_MASK) || paging_user_span(address, length, &first, &end) != 0)
        return -1;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 0);
        if (!pte || !(*pte & PTE_US)) return -1;
    }
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 0);
        pte_t entry = *pte & ~(PTE_P | PTE_RW | PTE_NX);
        if (readable || writable || executable) entry |= PTE_P;
        if (writable) entry |= PTE_RW;
        if (!executable) entry |= g_nx;
        pte_set(pte, entry);
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}

/* Whether every page in the range is mapped (accessible or not). */
int paging_user_range_mapped(paging_space_t* space, unsigned int address, unsigned int length) {
    unsigned int first, end;
    if (!space || (address & ~PAGE_MASK) || paging_user_span(address, length, &first, &end) != 0)
        return 0;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 0);
        if (!pte || !(*pte & PTE_US)) return 0;
    }
    return 1;
}

/* madvise(MADV_DONTNEED) on private memory: the pages read as zero again.
 * Shared and device frames keep their contents. */
int paging_zero_user_range(paging_space_t* space, unsigned int address, unsigned int length) {
    if (!paging_user_range_mapped(space, address, length)) return -1;
    unsigned int end = (address + length + PAGE_SIZE - 1u) & PAGE_MASK;
    for (unsigned int page = address; page < end; page += PAGE_SIZE) {
        pte_t entry = *user_pte(space, page, 0);
        if (!(entry & PTE_NOT_OWNED)) frame_zero(pte_pfn(entry));
    }
    return 0;
}

/* Returns the address of the first user-mapped page in [address, address +
 * length), or 0 when the whole range is unmapped. */
unsigned int paging_first_user_page(paging_space_t* space, unsigned int address, unsigned int length) {
    unsigned int first, end;
    if (!space || paging_user_span(address, length, &first, &end) != 0) return 0;
    for (unsigned int page = first; page < end; page += PAGE_SIZE) {
        pte_t* pte = user_pte(space, page, 0);
        if (!pte) {
            page = skip_table(page);   /* an unpopulated 2 MiB table */
            continue;
        }
        if (*pte & PTE_US) return page;
    }
    return 0;
}

/* Physical address behind `address` in the active address space. */
static int paging_translate(unsigned int address, u64* physical) {
    u64 pdpte = space_pdpt(g_active_space)[address >> 30];
    if (!(pdpte & PTE_P)) return -1;
    pte_t pde = table_of(pdpte)[(address >> 21) & 511u];
    if (!(pde & PTE_P)) return -1;
    if (pde & PTE_PS) {
        *physical = (pde & PTE_ADDR & ~(u64)(LARGE_SIZE - 1u)) | (address & (LARGE_SIZE - 1u));
        return 0;
    }
    pte_t pte = table_of(pde)[(address >> 12) & 511u];
    if (!(pte & PTE_P)) return -1;
    *physical = (pte & PTE_ADDR) | (address & ~PAGE_MASK);
    return 0;
}

int paging_is_identity_range(unsigned int address, unsigned int length) {
    if (!g_paging_ready) return 1;
    if (!length || address > 0xFFFFFFFFu - (length - 1u)) return 0;
    unsigned int end = address + (length - 1u);
    for (unsigned int page = address & PAGE_MASK;; page += PAGE_SIZE) {
        u64 physical;
        if (paging_translate(page, &physical) != 0 || physical != page) return 0;
        if (page >= (end & PAGE_MASK)) break;
    }
    return 1;
}

int paging_map_user_device(paging_space_t* space, unsigned int address,
                           unsigned int physical, unsigned int length) {
    unsigned int first, end;
    if (!space || (address & ~PAGE_MASK) || (physical & ~PAGE_MASK) || address < LOW_LIMIT ||
        physical > 0xFFFFFFFFu - (length - 1u) ||
        paging_user_span(address, length, &first, &end) != 0) return -1;
    if (paging_first_user_page(space, address, end - address)) return -1;
    for (unsigned int page = address; page < end; page += PAGE_SIZE) {
        pte_t* pte = pte_lookup(space, page, 1);
        if (!pte) {
            if (page > address) (void)paging_free_user_range(space, address, page - address);
            return -1;
        }
        unsigned int frame = physical + (page - address);
        pte_set(pte, (u64)frame | PTE_P | PTE_RW | PTE_US | device_cache_bits(frame) | PTE_DEVICE);
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}

void paging_revoke_device(unsigned int physical, unsigned int length) {
    if (!g_paging_ready || !length || physical > 0xFFFFFFFFu - (length - 1u)) return;
    u64 last = (u64)physical + (length - 1u);
    for (paging_space_t* space = g_spaces; space; space = space->next) {
        for (unsigned int i = 0; i < 3u; i++) {
            pte_t* pd = table_of(space->pdpt[i]);
            for (unsigned int d = i ? 0u : LOW_TABLES; d < 512u; d++) {
                if (!(pd[d] & PTE_P) || (pd[d] & PTE_PS)) continue;
                pte_t* table = table_of(pd[d]);
                for (unsigned int p = 0; p < 512u; p++) {
                    pte_t pte = table[p];
                    if ((pte & PTE_DEVICE) && (pte & PTE_ADDR) >= physical && (pte & PTE_ADDR) <= last)
                        pte_set(&table[p], 0);
                }
            }
        }
    }
    paging_flush_tlb();
}

paging_space_t* paging_clone_address_space(paging_space_t* src) {
    if (!g_paging_ready || !src) return (void*)0;
    paging_space_t* dst = paging_create_address_space();
    if (!dst) return (void*)0;
    for (unsigned int i = 0; i < 3u; i++) {
        pte_t* pd = table_of(src->pdpt[i]);
        for (unsigned int d = 0; d < 512u; d++) {
            if (!(pd[d] & PTE_P) || (pd[d] & PTE_PS)) continue;
            pte_t* table = table_of(pd[d]);
            for (unsigned int p = 0; p < 512u; p++) {
                pte_t pte = table[p];
                if (!(pte & PTE_US)) continue;
                unsigned int address = (i << 30) | (d << 21) | (p << 12);
                pte_t* target = user_pte(dst, address, 1);
                if (!target) goto fail;
                if (pte & PTE_NOT_OWNED) {
                    pte_set(target, pte);   /* device and shared memory are shared, not copied */
                    continue;
                }
                unsigned int pfn = pmm_alloc_user();
                if (!pfn) goto fail;
                frame_copy(pfn, pte_pfn(pte));
                pte_set(target, ((u64)pfn << 12) | (pte & ~PTE_ADDR));
            }
        }
    }
    if (shm_space_cloned(src, dst) != 0) goto fail;
    return dst;
fail:
    paging_destroy_address_space(dst);
    return (void*)0;
}

/* Shared memory frames: lowmem, so paging_frame_pointer can reach them. */
unsigned int paging_alloc_frame(void) {
    if (!g_paging_ready) return 0;
    return pmm_alloc_kernel() << 12;
}

void paging_free_frame(unsigned int frame) {
    if (frame) pmm_free(frame >> 12);
}

void* paging_frame_pointer(unsigned int frame) {
    return phys_to_kvirt(frame);
}

/* `count` contiguous zeroed lowmem frames for kernel objects that outgrow
 * the kernel heap (task tables, kernel stacks), from the top of lowmem
 * down; their kernel address, or 0. */
void* paging_alloc_kernel_pages(unsigned int count) {
    if (!g_paging_ready || !g_pmm_end_pfn || !count) return (void*)0;
    unsigned int flags = irq_save();
    unsigned int* words = pmm_words();
    unsigned int run = 0, found = 0;
    for (unsigned int pfn = g_pmm_low_pfn - 1u; pfn >= g_pmm_base_pfn;) {
        if ((pfn & 31u) == 31u && words[pfn >> 5] == 0xFFFFFFFFu) {
            run = 0;
            if (pfn < g_pmm_base_pfn + 32u) break;
            pfn -= 32u;
            continue;
        }
        if ((words[pfn >> 5] >> (pfn & 31u)) & 1u) run = 0;
        else if (++run == count) { found = pfn; break; }
        if (pfn == g_pmm_base_pfn) break;
        pfn--;
    }
    if (found)
        for (unsigned int i = 0; i < count; i++) pmm_set(found + i, 1);
    irq_restore(flags);
    if (!found) return (void*)0;
    void* pointer = phys_to_kvirt(found << 12);
    memset(pointer, 0, count * PAGE_SIZE);
    return pointer;
}

void paging_free_kernel_pages(void* pointer, unsigned int count) {
    if (!pointer || (unsigned int)pointer < KERNEL_BASE) return;
    unsigned int pfn = ((unsigned int)pointer - KERNEL_BASE) >> 12;
    unsigned int flags = irq_save();
    for (unsigned int i = 0; i < count; i++) pmm_free(pfn + i);
    irq_restore(flags);
}

static int map_user_pages(paging_space_t* space, unsigned int address, const unsigned int* entries,
                          unsigned int count, int writable, unsigned int shift) {
    if (!g_paging_ready || !space || !count || (address & ~PAGE_MASK) ||
        address < LOW_LIMIT || address >= USER_VIRT_LIMIT ||
        count > (USER_VIRT_LIMIT - address) / PAGE_SIZE) return -1;
    if (paging_first_user_page(space, address, count * PAGE_SIZE)) return -1;
    for (unsigned int i = 0; i < count; i++) {
        pte_t* pte = pte_lookup(space, address + i * PAGE_SIZE, 1);
        if (!pte) {
            if (i) (void)paging_free_user_range(space, address, i * PAGE_SIZE);
            return -1;
        }
        pte_set(pte, ((u64)entries[i] << shift) | PTE_P | PTE_US | PTE_SHARED | (writable ? PTE_RW : 0));
    }
    if (g_active_space == space) paging_flush_tlb();
    return 0;
}

int paging_map_user_frames(paging_space_t* space, unsigned int address,
                           const unsigned int* frames, unsigned int count, int writable) {
    return map_user_pages(space, address, frames, count, writable, 0);
}

int paging_user_page_is_shared(paging_space_t* space, unsigned int address) {
    pte_t* pte = space ? user_pte(space, address & PAGE_MASK, 0) : (pte_t*)0;
    return pte && (*pte & PTE_US) && (*pte & PTE_SHARED);
}

unsigned int paging_alloc_user_pfn(void) {
    return g_paging_ready ? pmm_alloc_user() : 0;
}

void paging_free_pfn(unsigned int pfn) {
    if (pfn) pmm_free(pfn);
}

int paging_map_user_pfns(paging_space_t* space, unsigned int address,
                         const unsigned int* pfns, unsigned int count, int writable) {
    return map_user_pages(space, address, pfns, count, writable, 12);
}
