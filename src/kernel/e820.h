#ifndef CYKOS_E820_H
#define CYKOS_E820_H

/* Physical memory map handed over by the boot path: BIOS E820 entries from
 * boot.s / stage2.asm / bios_installer.asm, or the Multiboot2 memory map
 * converted by uefi_entry.asm. The limit is repeated in those files. */
#define E820_COUNT_ADDRESS 0x04FCu
#define E820_MAP_ADDRESS   0x0500u
#define E820_ENTRY_LIMIT   64u    /* table ends at 0x1100 */
#define E820_TYPE_USABLE   1u

typedef struct __attribute__((packed)) {
    unsigned int base_low;
    unsigned int base_high;
    unsigned int length_low;
    unsigned int length_high;
    unsigned int type;
    unsigned int attributes;   /* bit 0: entry enabled */
} e820_entry_t;

static inline unsigned int e820_count(void) {
    unsigned int count = *(volatile unsigned int*)E820_COUNT_ADDRESS;
    return count > E820_ENTRY_LIMIT ? E820_ENTRY_LIMIT : count;
}

static inline const e820_entry_t* e820_entries(void) {
    return (const e820_entry_t*)E820_MAP_ADDRESS;
}

/* Clips an enabled entry to [start, end) below 4 GiB; 0 if it is disabled,
 * empty or entirely above 4 GiB. A range reaching past 4 GiB ends at
 * 0xFFFFFFFF. */
static inline int e820_entry_range(const e820_entry_t* entry, unsigned int* start, unsigned int* end) {
    if (!(entry->attributes & 1u) || entry->base_high != 0 ||
        (entry->length_low == 0 && entry->length_high == 0)) return 0;
    *start = entry->base_low;
    *end = entry->length_high || entry->length_low > 0xFFFFFFFFu - entry->base_low
        ? 0xFFFFFFFFu : entry->base_low + entry->length_low;
    return *end > *start;
}

/* True when every byte of [start, end) is usable RAM and no reserved entry
 * overlaps it. Implemented in heap.c. */
int e820_range_usable(unsigned int start, unsigned int end);

#endif
