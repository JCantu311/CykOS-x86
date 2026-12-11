/* ACPI, for powering off and resetting the machine.
 *
 * acpi_init finds the RSDP (from the Multiboot2 information on UEFI, or in
 * the EBDA and the BIOS area 0xE0000-0xFFFFF), then the FADT through the
 * RSDT or XSDT, and reads the \_S5 sleep type out of the DSDT's AML.
 * Powering off writes SLP_TYP | SLP_EN to the PM1 control registers;
 * resetting writes the FADT's reset value to its reset register. Only what
 * these two need is parsed: there is no AML interpreter. */
#include "acpi.h"

#include "cykastd.h"
#include "paging.h"

#define SLP_EN (1u << 13)
#define SCI_EN 1u
#define RESET_REG_SUP (1u << 10)

typedef struct {
    unsigned char space;      /* 0 memory, 1 system I/O, 2 PCI configuration */
    unsigned char bit_width, bit_offset, access_size;
    unsigned long long address;
} gas_t;

static struct {
    int ready;
    unsigned int pm1a_cnt, pm1b_cnt, smi_cmd;
    unsigned char acpi_enable;
    int s5;                   /* \_S5 was found */
    unsigned short slp_typa, slp_typb;
    int reset;                /* the reset register can be used */
    gas_t reset_reg;
    unsigned char reset_value;
} g_acpi;

extern unsigned int multiboot_info_pointer;

/* A kernel pointer to physical memory: directly in the identity map and
 * the low-memory window, else through a new device mapping. */
static const unsigned char* acpi_map(unsigned long long physical, unsigned int length) {
    if (!length || physical + length < physical) return 0;
    if (physical + length <= 0x02000000ull) return (const unsigned char*)(unsigned int)physical;
    if (physical + length <= 0xFFFFFFFFull) {
        const unsigned char* p = (const unsigned char*)paging_lowmem_pointer((unsigned int)physical, length);
        if (p) return p;
    }
    return (const unsigned char*)paging_ioremap(physical, length);
}

static int checksum_ok(const unsigned char* p, unsigned int length) {
    unsigned char sum = 0;
    for (unsigned int i = 0; i < length; i++) sum = (unsigned char)(sum + p[i]);
    return sum == 0;
}

static unsigned int u32_at(const unsigned char* p) {
    return p[0] | (unsigned int)p[1] << 8 | (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
}

static unsigned long long u64_at(const unsigned char* p) {
    return u32_at(p) | (unsigned long long)u32_at(p + 4) << 32;
}

static const unsigned char* rsdp_valid(const unsigned char* p) {
    if (memcmp(p, "RSD PTR ", 8) || !checksum_ok(p, 20)) return 0;
    if (p[15] >= 2 && !checksum_ok(p, 36)) return 0; /* the ACPI 2.0 part */
    return p;
}

static const unsigned char* scan_rsdp(unsigned int start, unsigned int length) {
    for (unsigned int a = start & ~15u; a + 36 <= start + length; a += 16) {
        const unsigned char* p = rsdp_valid((const unsigned char*)a);
        if (p) return p;
    }
    return 0;
}

/* The RSDP from GRUB's Multiboot2 tags 15 (ACPI 2.0+) or 14 (ACPI 1.0). */
static const unsigned char* multiboot_rsdp(void) {
    if (!multiboot_info_pointer) return 0;
    const unsigned int* info = (const unsigned int*)multiboot_info_pointer;
    unsigned int total = info[0];
    if (total < 16u || multiboot_info_pointer > 0xFFFFFFFFu - total) return 0;
    unsigned int cursor = multiboot_info_pointer + 8u, end = multiboot_info_pointer + total;
    const unsigned char* old = 0;
    while (cursor + 8u <= end) {
        const unsigned int* tag = (const unsigned int*)cursor;
        unsigned int type = tag[0], size = tag[1];
        if (type == 0 || size < 8u || size > end - cursor) break;
        if ((type == 14 || type == 15) && size >= 8u + 20u) {
            const unsigned char* p = rsdp_valid((const unsigned char*)(cursor + 8u));
            if (p && type == 15) return p;
            if (p) old = p;
        }
        cursor += (size + 7u) & ~7u;
    }
    return old;
}

static const unsigned char* find_rsdp(void) {
    const unsigned char* p = multiboot_rsdp();
    if (p) return p;
    unsigned int ebda = (unsigned int)*(volatile unsigned short*)0x40E << 4;
    if (ebda >= 0x80000 && ebda < 0xA0000 && (p = scan_rsdp(ebda, 1024))) return p;
    return scan_rsdp(0xE0000, 0x20000);
}

/* Maps a whole table (header first, for its length); 0 if it is damaged. */
static const unsigned char* map_table(unsigned long long physical) {
    const unsigned char* h = acpi_map(physical, 36);
    if (!h) return 0;
    unsigned int length = u32_at(h + 4);
    if (length < 36 || length > 16u * 1024 * 1024) return 0;
    const unsigned char* t = acpi_map(physical, length);
    return t && checksum_ok(t, length) ? t : 0;
}

/* The value of an AML integer at p (ZeroOp, OneOp, BytePrefix, WordPrefix
 * or a small constant); advances p. */
static int aml_integer(const unsigned char** p, const unsigned char* end, unsigned int* value) {
    const unsigned char* c = *p;
    if (c >= end) return 0;
    if (*c == 0x0A && c + 1 < end) *value = c[1], *p = c + 2;
    else if (*c == 0x0B && c + 2 < end) *value = c[1] | (unsigned int)c[2] << 8, *p = c + 3;
    else if (*c == 0x00 || *c == 0x01) *value = *c, *p = c + 1;
    else if (*c < 0x0A) *value = *c, *p = c + 1;
    else return 0;
    return 1;
}

/* Finds Name(_S5_, Package() { SLP_TYPa, SLP_TYPb, ... }) in the DSDT. */
static void find_s5(const unsigned char* dsdt) {
    unsigned int length = u32_at(dsdt + 4);
    const unsigned char* end = dsdt + length;
    for (const unsigned char* p = dsdt + 36; p + 8 < end; p++) {
        if (memcmp(p, "_S5_", 4)) continue;
        /* NameOp before the name (perhaps with a root prefix), PackageOp after. */
        if (!(p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08)) || p[4] != 0x12) continue;
        const unsigned char* c = p + 5;
        c += 1 + ((*c >> 6) & 3); /* PkgLength */
        c++;                      /* NumElements */
        unsigned int a, b;
        if (!aml_integer(&c, end, &a) || !aml_integer(&c, end, &b)) continue;
        g_acpi.slp_typa = (unsigned short)(a & 7);
        g_acpi.slp_typb = (unsigned short)(b & 7);
        g_acpi.s5 = 1;
        return;
    }
}

static void read_fadt(const unsigned char* f) {
    unsigned int length = u32_at(f + 4);
    unsigned char revision = f[8];
    if (length < 116) return;
    g_acpi.smi_cmd = u32_at(f + 48);
    g_acpi.acpi_enable = f[52];
    g_acpi.pm1a_cnt = u32_at(f + 64);
    g_acpi.pm1b_cnt = u32_at(f + 68);
    if (length >= 129 && revision >= 2 && (u32_at(f + 112) & RESET_REG_SUP)) {
        g_acpi.reset_reg.space = f[116];
        g_acpi.reset_reg.bit_width = f[117];
        g_acpi.reset_reg.address = u64_at(f + 120);
        g_acpi.reset_value = f[128];
        g_acpi.reset = g_acpi.reset_reg.address != 0 && g_acpi.reset_reg.space <= 2;
    }
    unsigned long long dsdt = u32_at(f + 40);
    if (length >= 148 && u64_at(f + 140)) dsdt = u64_at(f + 140);
    const unsigned char* d = dsdt ? map_table(dsdt) : 0;
    if (d && !memcmp(d, "DSDT", 4)) find_s5(d);
}

int acpi_init(void) {
    const unsigned char* rsdp = find_rsdp();
    if (!rsdp) return -1;
    int xsdt = rsdp[15] >= 2 && u64_at(rsdp + 24) != 0;
    const unsigned char* root = map_table(xsdt ? u64_at(rsdp + 24) : u32_at(rsdp + 16));
    if (!root) return -1;
    unsigned int entry = xsdt ? 8 : 4, count = (u32_at(root + 4) - 36) / entry;
    for (unsigned int i = 0; i < count; i++) {
        const unsigned char* e = root + 36 + i * entry;
        unsigned long long address = xsdt ? u64_at(e) : u32_at(e);
        const unsigned char* h = acpi_map(address, 36);
        if (!h || memcmp(h, "FACP", 4)) continue;
        const unsigned char* f = map_table(address);
        if (f) read_fadt(f);
        break;
    }
    g_acpi.ready = g_acpi.pm1a_cnt != 0;
    return g_acpi.ready ? 0 : -1;
}

int acpi_can_power_off(void) { return g_acpi.ready && g_acpi.s5; }

int acpi_power_off(void) {
    if (!acpi_can_power_off()) return -1;
    /* Switch to ACPI mode first if the firmware left the machine in legacy mode. */
    if (g_acpi.smi_cmd && g_acpi.acpi_enable && !(inw((unsigned short)g_acpi.pm1a_cnt) & SCI_EN)) {
        outb((unsigned short)g_acpi.smi_cmd, g_acpi.acpi_enable);
        for (int i = 0; i < 300 && !(inw((unsigned short)g_acpi.pm1a_cnt) & SCI_EN); i++) msecwait(10);
    }
    outw((unsigned short)g_acpi.pm1a_cnt, (unsigned short)(g_acpi.slp_typa << 10 | SLP_EN));
    if (g_acpi.pm1b_cnt) outw((unsigned short)g_acpi.pm1b_cnt, (unsigned short)(g_acpi.slp_typb << 10 | SLP_EN));
    msecwait(500);
    return -1; /* still running */
}

int acpi_reset(void) {
    if (!g_acpi.reset) return -1;
    gas_t* r = &g_acpi.reset_reg;
    if (r->space == 1) {
        outb((unsigned short)r->address, g_acpi.reset_value);
    } else if (r->space == 0) {
        volatile unsigned char* p = (volatile unsigned char*)acpi_map(r->address, 1);
        if (p) *p = g_acpi.reset_value;
    } else if (r->space == 2) {
        /* PCI configuration space: device, function and offset in the address. */
        unsigned int dev = (unsigned int)(r->address >> 32) & 0xFFFF, fn = (unsigned int)(r->address >> 16) & 0xFFFF;
        unsigned int off = (unsigned int)r->address & 0xFFFF;
        outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (off & 0xFC));
        outb((unsigned short)(0xCFC + (off & 3)), g_acpi.reset_value);
    }
    msecwait(500);
    return -1;
}
