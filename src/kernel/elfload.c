/* The ELF loader and dynamic linker for user programs and kernel modules:
 * checks ELF headers, loads segments (read-only pages of libraries from the
 * file cache), loads DT_NEEDED libraries and applies relocations. */

#include "usercmd.h"
#include "usercmd_internal.h"
#include "vfs.h"
#include "cykastd.h"
#include "heap.h"
#include "exports.h"
#include "paging.h"
#include "filecache.h"
#include "../../libc/include/cykos/errno.h"

int image_range(unsigned int vaddr, unsigned int length,
                unsigned int min_vaddr, unsigned int max_vaddr) {
    return vaddr >= min_vaddr && vaddr <= max_vaddr && length <= max_vaddr - vaddr;
}

static int zero_elf_bss(const elf32_phdr_t* ph, unsigned int count,
                        unsigned int load_bias) {
    for (unsigned int i = 0; i < count; i++) {
        if (ph[i].type != ELF_PT_LOAD || ph[i].memsz <= ph[i].filesz) continue;
        unsigned int bss_start = load_bias + ph[i].vaddr + ph[i].filesz;
        unsigned int remaining = ph[i].memsz - ph[i].filesz;
        while (remaining) {
            if (g_usercmd_cancel_requested) return -1;
            unsigned int chunk = remaining > 4096u ? 4096u : remaining;
            memset((void*)bss_start, 0, chunk);
            bss_start += chunk;
            remaining -= chunk;
        }
    }
    return 0;
}

/* With g_dyn_stream set, a library's segments are read straight from its
 * file and `file` holds only its headers (dyn_open_library_file). */
static const vfs_file_t* g_dyn_stream;

/* Pages of a streamed library's read-only segments mapped from the file
 * cache, so that the processes using the library share them. */
#define DYN_MAX_SHARED 32   /* one per PT_LOAD at most; programs have <= 32 headers */
typedef struct {
    unsigned int count;
    unsigned int start[DYN_MAX_SHARED];
    unsigned int end[DYN_MAX_SHARED];
} dyn_shared_t;

/* Whether the page at `page` (load-bias address) is part of a PT_LOAD
 * segment other than `self`. */
static int dyn_page_in_other_segment(const elf32_phdr_t* ph, unsigned int count, unsigned int self,
                                     unsigned int load_bias, unsigned int page) {
    for (unsigned int i = 0; i < count; i++) {
        if (i == self || ph[i].type != ELF_PT_LOAD || !ph[i].memsz) continue;
        unsigned int start = load_bias + ph[i].vaddr, end = start + ph[i].memsz;
        if (start < page + 4096u && end > page) return 1;
    }
    return 0;
}

/* Maps the whole pages of read-only segment `i` that no other segment
 * touches from the file cache; returns the range in *lo, *hi (equal when
 * nothing was shared). */
static void dyn_share_segment(const elf32_phdr_t* ph, unsigned int count, unsigned int i,
                              unsigned int load_bias, unsigned int* lo, unsigned int* hi) {
    unsigned int start = load_bias + ph[i].vaddr;
    unsigned int file_end = start + ph[i].filesz;
    *lo = *hi = start;
    if ((ph[i].flags & ELF_PF_W) || ph[i].filesz < 4096u || (ph[i].offset & 4095u) != (start & 4095u))
        return;
    unsigned int first = start & ~4095u;
    /* With bss in the segment its last page must read zero past the file
     * data: stop before it. Otherwise the last page may end in file bytes,
     * as with a file mapping. */
    unsigned int last = ph[i].memsz > ph[i].filesz ? file_end & ~4095u : (file_end + 4095u) & ~4095u;
    while (first < last && dyn_page_in_other_segment(ph, count, i, load_bias, first)) first += 4096u;
    while (last > first && dyn_page_in_other_segment(ph, count, i, load_bias, last - 4096u)) last -= 4096u;
    if (first >= last) return;
    paging_space_t* space = paging_get_active_address_space();
    unsigned int offset = ph[i].offset - (start - first);
    if (!space || paging_free_user_range(space, first, last - first) != 0) return;
    if (filecache_map(space, g_dyn_stream, offset, first, last - first, (ph[i].flags & ELF_PF_X) != 0) != 0) {
        /* Not shared after all: fresh pages, read below like the rest. */
        if (paging_alloc_user_range(space, first, last - first) != 0) return;
        return;
    }
    *lo = first;
    *hi = last;
}

static int copy_elf_load_segments(const unsigned char* file,
                                  const elf32_phdr_t* ph, unsigned int count,
                                  unsigned int load_bias, dyn_shared_t* shared) {
    for (unsigned int i = 0; i < count; i++) {
        if (ph[i].type != ELF_PT_LOAD || !ph[i].memsz) continue;
        unsigned int destination = load_bias + ph[i].vaddr;
        if (g_dyn_stream) {
            unsigned int lo = destination, hi = destination;
            if (shared && shared->count < DYN_MAX_SHARED) dyn_share_segment(ph, count, i, load_bias, &lo, &hi);
            if (hi > lo) {
                shared->start[shared->count] = lo;
                shared->end[shared->count] = hi;
                shared->count++;
            }
            /* What is left of the segment around the shared pages. */
            unsigned int end = destination + ph[i].filesz;
            unsigned int head_end = hi > lo ? (lo > destination ? lo : destination) : end;
            if (head_end > destination &&
                vfs_read_at(g_dyn_stream, ph[i].offset, (void*)destination, head_end - destination) !=
                    (int)(head_end - destination)) return -1;
            if (hi > lo && hi < end &&
                vfs_read_at(g_dyn_stream, ph[i].offset + (hi - destination), (void*)hi, end - hi) != (int)(end - hi))
                return -1;
            continue;
        }
        unsigned int source = ph[i].offset;
        unsigned int remaining = ph[i].filesz;
        while (remaining) {
            if (g_usercmd_cancel_requested) return -1;
            unsigned int chunk = remaining > 4096u ? 4096u : remaining;
            memcpy((void*)destination, file + source, chunk);
            destination += chunk;
            source += chunk;
            remaining -= chunk;
        }
    }
    return 0;
}

static int dyn_in_shared(const dyn_shared_t* shared, unsigned int page) {
    for (unsigned int r = 0; r < shared->count; r++)
        if (page >= shared->start[r] && page < shared->end[r]) return 1;
    return 0;
}

/* A relocation would write into shared pages (text relocations): give each
 * such page a private copy first. Returns -1 when memory ran out. */
static int dyn_unshare_relocated(const dyn_shared_t* shared, unsigned int load_bias,
                                 unsigned int rel_vaddr, unsigned int rel_size, unsigned int entry_size) {
    if (!shared->count || !rel_size || entry_size < sizeof(elf32_rel_t)) return 0;
    paging_space_t* space = paging_get_active_address_space();
    unsigned char* copy = (unsigned char*)0;
    int result = 0;
    for (unsigned int at = 0; result == 0 && at + sizeof(elf32_rel_t) <= rel_size; at += entry_size) {
        const elf32_rel_t* rel = (const elf32_rel_t*)(load_bias + rel_vaddr + at);
        unsigned int place = load_bias + rel->offset;
        unsigned int pages[2] = { place & ~4095u, (place + 3u) & ~4095u };   /* the word may straddle */
        for (unsigned int k = 0; k < 2 && result == 0; k++) {
            if ((k && pages[1] == pages[0]) || !dyn_in_shared(shared, pages[k]) ||
                !paging_user_page_is_shared(space, pages[k])) continue;
            if (!copy && !(copy = (unsigned char*)malloc(4096u))) {
                result = -1;
                break;
            }
            memcpy(copy, (const void*)pages[k], 4096u);
            if (paging_free_user_range(space, pages[k], 4096u) != 0 ||
                paging_alloc_user_range(space, pages[k], 4096u) != 0) result = -1;
            else memcpy((void*)pages[k], copy, 4096u);
        }
    }
    if (copy) free(copy);
    return result;
}

/* A new zeroed module at the end of the table; its index, or -1. */
int dyn_table_add(dyn_table_t* t) {
    if (t->count == t->capacity) {
        unsigned int wanted = t->capacity ? t->capacity * 2u : 8u;
        dyn_module_t* bigger = (dyn_module_t*)kcalloc(wanted, sizeof(dyn_module_t));
        if (!bigger) return -1;
        if (t->modules) {
            memcpy(bigger, t->modules, t->count * sizeof(dyn_module_t));
            free(t->modules);
        }
        t->modules = bigger;
        t->capacity = wanted;
    }
    memset(&t->modules[t->count], 0, sizeof(dyn_module_t));
    return (int)t->count++;
}

void dyn_table_free(dyn_table_t* t) {
    if (t->modules) free(t->modules);
    t->modules = (dyn_module_t*)0;
    t->count = t->capacity = 0;
}

/* A copy for a forked child, which then owns it. */
int dyn_table_copy(dyn_table_t* to, const dyn_table_t* from) {
    *to = *from;
    if (!from->capacity) return 0;
    to->modules = (dyn_module_t*)kmalloc(from->capacity * sizeof(dyn_module_t));
    if (!to->modules) {
        to->count = to->capacity = 0;
        return -1;
    }
    memcpy(to->modules, from->modules, from->capacity * sizeof(dyn_module_t));
    return 0;
}

/* When set, each module (and each dependency) gets its own region from this
 * function instead of the next address of a fixed arena: high-address
 * programs place libraries in their mmap window, sized to each library. */
unsigned int (*g_dyn_place)(unsigned int span);

static char dyn_to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int dyn_str_eq_nocase(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (dyn_to_upper(*a) != dyn_to_upper(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

static const char* dyn_basename(const char* path) {
    if (!path) return "";
    const char* last = path;
    for (const char* p = path; *p; p++) {
        if (*p == '/' || *p == '\\') last = p + 1;
    }
    return last;
}

static unsigned int elf_sysv_hash(const char* name) {
    unsigned int h = 0, g;
    while (*name) {
        h = (h << 4) + (unsigned char)*name++;
        g = h & 0xF0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

static const elf32_sym_t* dyn_find_symbol_in_module(const dyn_module_t* mod,
                                                     const char* name) {
    if (!mod || !mod->used || !mod->symtab || !mod->strtab || !name) return (void*)0;
    if (mod->hash && mod->hash[0] > 0) {
        unsigned int nbucket = mod->hash[0];
        unsigned int nchain = mod->hash[1];
        const unsigned int* buckets = &mod->hash[2];
        const unsigned int* chains = &mod->hash[2 + nbucket];
        unsigned int idx = buckets[elf_sysv_hash(name) % nbucket];
        unsigned int guard = 0;
        while (idx != 0 && idx < mod->sym_count && idx < nchain && guard++ < nchain) {
            const elf32_sym_t* sym = &mod->symtab[idx];
            if (sym->shndx != ELF_SHN_UNDEF && (sym->info >> 4) != 0 && sym->name < mod->str_size) {
                const char* sname = mod->strtab + sym->name;
                unsigned int n = 0;
                while (sname[n] && name[n] && sname[n] == name[n]) n++;
                if (sname[n] == '\0' && name[n] == '\0') return sym;
            }
            idx = chains[idx];
        }
        return (void*)0;
    }

    for (unsigned int i = 1; i < mod->sym_count; i++) {
        const elf32_sym_t* sym = &mod->symtab[i];
        if (sym->shndx == ELF_SHN_UNDEF || (sym->info >> 4) == 0 || sym->name >= mod->str_size) continue;
        const char* sname = mod->strtab + sym->name;
        unsigned int n = 0;
        while (sname[n] && name[n] && sname[n] == name[n]) n++;
        if (sname[n] == '\0' && name[n] == '\0') return sym;
    }
    return (void*)0;
}

int dyn_lookup_in_module(const dyn_module_t* mod, const char* name, unsigned int* out_addr) {
    const elf32_sym_t* sym = dyn_find_symbol_in_module(mod, name);
    if (!sym || !out_addr) return -1;
    *out_addr = sym->shndx == ELF_SHN_ABS ? sym->value : mod->load_bias + sym->value;
    return 0;
}

static int dyn_lookup_global_tls(const dyn_module_t* modules, unsigned int module_count,
                                 const char* name, const dyn_module_t** out_module,
                                 const elf32_sym_t** out_symbol) {
    if (!modules || !name || !out_module || !out_symbol) return -1;
    for (unsigned int i = 0; i < module_count; i++) {
        const elf32_sym_t* sym = dyn_find_symbol_in_module(&modules[i], name);
        if (sym) {
            *out_module = &modules[i];
            *out_symbol = sym;
            return 0;
        }
    }
    return -1;
}

int dyn_lookup_global(const dyn_module_t* modules, unsigned int module_count,
                      const char* name, unsigned int* out_addr) {
    if (!modules || !name || !out_addr) return -1;
    for (unsigned int i = 0; i < module_count; i++) {
        if (modules[i].used && dyn_lookup_in_module(&modules[i], name, out_addr) == 0) {
            return 0;
        }
    }
    return -1;
}

int dyn_find_loaded(const dyn_module_t* modules, unsigned int module_count, const char* name) {
    const char* base = dyn_basename(name);
    for (unsigned int i = 0; i < module_count; i++) {
        if (modules[i].used && dyn_str_eq_nocase(modules[i].name, base)) {
            return (int)i;
        }
    }
    return -1;
}

/* The file of a library being loaded, from the kernel heap: all of it for
 * ordinary programs, only its headers for high-address programs, whose
 * libraries (WebKit's is over 100 MB) are read segment by segment straight
 * into place (g_dyn_stream). */
static vfs_file_t g_dyn_stream_file;

void dyn_file_free(unsigned char* file, unsigned int size) {
    (void)size;
    if (file) free(file);
    g_dyn_stream = (const vfs_file_t*)0;
}

/* Reads the ELF and program headers of `entry` for a streamed load. */
static unsigned char* dyn_read_headers(const vfs_file_t* entry) {
    elf32_ehdr_t eh;
    if (vfs_read_at(entry, 0, &eh, sizeof(eh)) != (int)sizeof(eh) ||
        eh.phentsize != sizeof(elf32_phdr_t) || eh.phnum == 0 || eh.phnum > 32 ||
        eh.phoff > entry->size) return (unsigned char*)0;
    unsigned int length = eh.phoff + eh.phnum * (unsigned int)sizeof(elf32_phdr_t);
    if (length < eh.phoff || length > entry->size) return (unsigned char*)0;
    unsigned char* buf = (unsigned char*)malloc(length);
    if (!buf) return (unsigned char*)0;
    if (vfs_read_at(entry, 0, buf, length) != (int)length) {
        free(buf);
        return (unsigned char*)0;
    }
    g_dyn_stream_file = *entry;
    g_dyn_stream = &g_dyn_stream_file;
    return buf;
}

int dyn_open_library_file(const char* name, unsigned char** out_buf, unsigned int* out_size) {
    if (!name || !name[0] || !out_buf || !out_size) return -1;
    const char* prefixes[] = { "", "/USR/LIB/", "/LIB/", "/USR/BIN/" };
    char path[VFS_PATH_MAX];
    vfs_file_t entry;

    for (unsigned int p = 0; p < 4u; p++) {
        if (p == 0 && name[0] != '/') continue;
        unsigned int pos = 0;
        const char* pre = prefixes[p];
        while (*pre && pos < sizeof(path) - 1u) path[pos++] = *pre++;
        const char* n = (p == 0) ? name : dyn_basename(name);
        while (*n && pos < sizeof(path) - 1u) path[pos++] = dyn_to_upper(*n++);
        path[pos] = '\0';

        if (vfs_find_file(path, &entry) != 0 || entry.size < sizeof(elf32_ehdr_t)) continue;
        if (g_dyn_place) {
            if (entry.size > USER_HIGH_FILE_MAX) continue;
            unsigned char* headers = dyn_read_headers(&entry);
            if (!headers) return -1;
            *out_buf = headers;
            *out_size = entry.size;
            return 0;
        }
        if (entry.size > USER_APP_FILE_MAX) continue;
        unsigned char* buf = (unsigned char*)malloc(entry.size);
        if (!buf) return -1;
        if (vfs_read_at(&entry, 0, buf, entry.size) == (int)entry.size) {
            *out_buf = buf;
            *out_size = entry.size;
            return 0;
        }
        free(buf);
        return -1;
    }
    return -1;
}

int resolve_elf_relocations(unsigned int load_bias,
                            unsigned int min_vaddr, unsigned int max_vaddr,
                            unsigned int rel_vaddr, unsigned int rel_size,
                            unsigned int rel_entry_size,
                            unsigned int sym_vaddr, unsigned int sym_count,
                            unsigned int str_vaddr, unsigned int str_size,
                            const dyn_module_t* modules, unsigned int module_count,
                            unsigned int module_id,
                            int* has_kernel_import) {
    if (rel_size == 0) return 0;
    if (rel_entry_size != sizeof(elf32_rel_t) || rel_size % rel_entry_size != 0 ||
        !image_range(rel_vaddr, rel_size, min_vaddr, max_vaddr)) return -1;

    elf32_rel_t* rels = (elf32_rel_t*)(load_bias + rel_vaddr);
    elf32_sym_t* symbols = (elf32_sym_t*)(load_bias + sym_vaddr);
    const char* strings = (const char*)(load_bias + str_vaddr);
    unsigned int count = rel_size / rel_entry_size;
    for (unsigned int i = 0; i < count; i++) {
        unsigned int type = rels[i].info & 0xFF;
        unsigned int symbol_index = rels[i].info >> 8;
        if (type == ELF_R_386_NONE) continue;
        if (!image_range(rels[i].offset, sizeof(unsigned int), min_vaddr, max_vaddr)) return -1;
        unsigned int* place = (unsigned int*)(load_bias + rels[i].offset);
        if (type == ELF_R_386_RELATIVE) {
            *place += load_bias;
            continue;
        }
        if (type == ELF_R_386_TLS_DTPMOD32 || type == ELF_R_386_TLS_DTPOFF32) {
            if (!modules || !module_id || symbol_index >= sym_count) return -1;
            unsigned int target_module_id = module_id;
            unsigned int target_offset = 0;
            if (symbol_index != 0) {
                elf32_sym_t* symbol = &symbols[symbol_index];
                const dyn_module_t* owner = (void*)0;
                const elf32_sym_t* owner_symbol = symbol;
                if (symbol->shndx == ELF_SHN_UNDEF) {
                    if (symbol->name >= str_size) return -1;
                    const char* name = strings + symbol->name;
                    if (dyn_lookup_global_tls(modules, module_count, name,
                                              &owner, &owner_symbol) != 0) return -1;
                } else {
                    for (unsigned int m = 0; m < module_count; m++) {
                        if (modules[m].tls_module_id == module_id) {
                            owner = &modules[m];
                            break;
                        }
                    }
                }
                if (!owner || !owner->tls_module_id ||
                    (owner_symbol->info & 0xFu) != ELF_STT_TLS ||
                    owner_symbol->value >= owner->tls_memory_size) return -1;
                target_module_id = owner->tls_module_id;
                target_offset = owner_symbol->value;
            }
            if (type == ELF_R_386_TLS_DTPMOD32) *place = target_module_id;
            else *place += target_offset;
            continue;
        }
        if (type == ELF_R_386_TLS_TPOFF || type == ELF_R_386_TLS_TPOFF32) {
            /* Initial-exec TLS (code built without -fPIC): only the program's
             * own TLS block has a fixed place, just below the thread
             * pointer (load_high_elf32_streaming), so only its variables. */
            if (symbol_index == 0 || symbol_index >= sym_count || symbols[symbol_index].name >= str_size) return -1;
            const dyn_module_t* owner = (const dyn_module_t*)0;
            const elf32_sym_t* variable = (const elf32_sym_t*)0;
            if (dyn_lookup_global_tls(modules, module_count, strings + symbols[symbol_index].name,
                                      &owner, &variable) != 0 ||
                owner->tls_module_id != CYKOS_TLS_MAIN_MODULE ||
                (variable->info & 0xFu) != ELF_STT_TLS || variable->value >= owner->tls_memory_size) return -1;
            unsigned int block = (owner->tls_memory_size + owner->tls_alignment - 1u) & ~(owner->tls_alignment - 1u);
            if (type == ELF_R_386_TLS_TPOFF) *place += variable->value - block;
            else *place += block - variable->value;
            continue;
        }
        if (type == ELF_R_386_COPY) {
            /* A program's copy of a library's data object: take its initial
             * value from the library that defines it (not the program). */
            if (symbol_index == 0 || symbol_index >= sym_count) return -1;
            const elf32_sym_t* symbol = &symbols[symbol_index];
            if (symbol->name >= str_size || !image_range(rels[i].offset, symbol->size, min_vaddr, max_vaddr))
                return -1;
            const char* name = strings + symbol->name;
            const dyn_module_t* owner = (const dyn_module_t*)0;
            const elf32_sym_t* source = (const elf32_sym_t*)0;
            for (unsigned int m = 0; m < module_count && !source; m++) {
                if (!modules[m].used || modules[m].symtab == symbols) continue;
                source = dyn_find_symbol_in_module(&modules[m], name);
                owner = &modules[m];
            }
            if (!source || source->size < symbol->size ||
                !image_range(source->value, symbol->size, owner->min_vaddr, owner->max_vaddr)) return -1;
            memcpy(place, (const void*)(owner->load_bias + source->value), symbol->size);
            continue;
        }
        if (type != ELF_R_386_32 && type != ELF_R_386_PC32 &&
            type != ELF_R_386_GLOB_DAT && type != ELF_R_386_JMP_SLOT) return -1;
        if (symbol_index >= sym_count) return -1;

        elf32_sym_t* symbol = &symbols[symbol_index];
        unsigned int symbol_address = 0;
        if (symbol->shndx == ELF_SHN_UNDEF) {
            if (symbol->name >= str_size) return -1;
            unsigned int remain = str_size - symbol->name;
            unsigned int n = 0;
            while (n < remain && strings[symbol->name + n]) n++;
            if (n == remain) return -1;
            const char* sym_name = strings + symbol->name;
            if (dyn_lookup_global(modules, module_count, sym_name, &symbol_address) == 0) {
                /* Resolved from a loaded shared library. */
            } else if (kernel_export_resolve(sym_name, &symbol_address) == 0) {
                if (has_kernel_import) *has_kernel_import = 1;
            } else if ((symbol->info >> 4) == ELF_STB_WEAK) {
                symbol_address = 0;
            } else {
                return -1;
            }
        } else if (symbol->shndx == ELF_SHN_ABS) {
            symbol_address = symbol->value;
        } else {
            if (symbol->value < min_vaddr || symbol->value >= max_vaddr) return -1;
            symbol_address = load_bias + symbol->value;
            /* A global symbol of default visibility can be interposed: the
             * first module that defines it wins (the program, then the
             * libraries in load order), as on other ELF systems. This is
             * what makes a library see the program's copy of its data. */
            if ((symbol->info >> 4) != 0 && (symbol->other & 3u) == 0 && symbol->name < str_size) {
                unsigned int first = 0;
                if (dyn_lookup_global(modules, module_count, strings + symbol->name, &first) == 0)
                    symbol_address = first;
            }
        }

        if (type == ELF_R_386_32) *place += symbol_address;
        else if (type == ELF_R_386_PC32) *place += symbol_address - (unsigned int)place;
        else *place = symbol_address;
    }
    return 0;
}

int load_elf_et_dyn_internal(const char* mod_name,
                             const unsigned char* file, unsigned int file_size,
                             unsigned char* load_area, unsigned int capacity,
                             unsigned int min_vaddr_limit, unsigned int* entry_out,
                             dyn_table_t* table,
                             unsigned int* next_addr, int allow_needed,
                             int* has_kernel_import, int* out_slot) {
    const elf32_ehdr_t* eh = (const elf32_ehdr_t*)file;
    if (file_size < sizeof(*eh) || eh->ident[0] != 0x7F || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F' || eh->ident[4] != 1 ||
        eh->ident[5] != 1 || eh->type != ELF_ET_DYN || eh->machine != ELF_EM_386 ||
        eh->phentsize != sizeof(elf32_phdr_t) || eh->phnum == 0 || eh->phnum > 32 ||
        eh->phoff > file_size || eh->phnum > (file_size - eh->phoff) / eh->phentsize) return -1;

    const elf32_phdr_t* ph = (const elf32_phdr_t*)(file + eh->phoff);
    unsigned int min_vaddr = 0xFFFFFFFFu;
    unsigned int max_vaddr = 0;
    unsigned int dynamic_vaddr = 0;
    unsigned int dynamic_size = 0;
    elf32_phdr_t tls = {0};
    int saw_tls = 0;
    int has_tls = 0;
    int executable_segment = 0;
    for (unsigned int i = 0; i < eh->phnum; i++) {
        if (ph[i].type == ELF_PT_TLS) {
            if (saw_tls || ph[i].filesz > ph[i].memsz ||
                ph[i].vaddr > 0xFFFFFFFFu - ph[i].memsz) return -1;
            saw_tls = 1;
            tls = ph[i];
            has_tls = ph[i].memsz != 0;
        }
        if (ph[i].type == ELF_PT_DYNAMIC) {
            dynamic_vaddr = ph[i].vaddr;
            dynamic_size = ph[i].memsz;
        }
        if (ph[i].type != ELF_PT_LOAD) continue;
        if (ph[i].filesz > ph[i].memsz || ph[i].offset > file_size ||
            ph[i].filesz > file_size - ph[i].offset ||
            ph[i].vaddr > 0xFFFFFFFFu - ph[i].memsz) return -1;
        if (ph[i].vaddr < min_vaddr) min_vaddr = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > max_vaddr) max_vaddr = ph[i].vaddr + ph[i].memsz;
        if (ph[i].flags & ELF_PF_X) executable_segment = 1;
    }
    if (has_tls) {
        unsigned int alignment = tls.align > 1u ? tls.align : 1u;
        int tls_loaded = 0;
        if ((alignment & (alignment - 1u)) != 0) return -1;
        for (unsigned int i = 0; i < eh->phnum; i++) {
            if (ph[i].type == ELF_PT_LOAD && tls.vaddr >= ph[i].vaddr &&
                tls.vaddr <= ph[i].vaddr + ph[i].memsz &&
                tls.memsz <= ph[i].vaddr + ph[i].memsz - tls.vaddr) {
                unsigned int relative = tls.vaddr - ph[i].vaddr;
                if (relative <= ph[i].filesz &&
                    tls.filesz <= ph[i].filesz - relative &&
                    tls.offset == ph[i].offset + relative) {
                    tls_loaded = 1;
                    break;
                }
            }
        }
        if (!tls_loaded) return -1;
    }
    if (g_dyn_place && min_vaddr != 0xFFFFFFFFu && max_vaddr > min_vaddr) {
        unsigned int page_offset = min_vaddr & 4095u;
        unsigned int span = (max_vaddr - min_vaddr + page_offset + 4095u) & ~4095u;
        unsigned int placed = span ? g_dyn_place(span) : 0;
        if (!placed) return -1;
        load_area = (unsigned char*)(placed + page_offset);
        capacity = span - page_offset;
    }
    if (min_vaddr == 0xFFFFFFFFu || max_vaddr <= min_vaddr ||
        min_vaddr > min_vaddr_limit || max_vaddr - min_vaddr > capacity ||
        !executable_segment || !dynamic_vaddr || !dynamic_size ||
        !image_range(dynamic_vaddr, dynamic_size, min_vaddr, max_vaddr)) return -1;

    unsigned int load_base = (unsigned int)load_area;
    if (load_base < min_vaddr) return -1;
    unsigned int load_bias = load_base - min_vaddr;
    if (load_bias > 0xFFFFFFFFu - max_vaddr ||
        capacity > 0xFFFFFFFFu - load_base ||
        load_bias + max_vaddr > load_base + capacity) return -1;
    unsigned int dyn_limit = load_base + capacity;

    dyn_shared_t shared;
    shared.count = 0;
    if (zero_elf_bss(ph, eh->phnum, load_bias) != 0 ||
        copy_elf_load_segments(file, ph, eh->phnum, load_bias, &shared) != 0) return -1;

    unsigned int hash_vaddr = 0, sym_vaddr = 0, str_vaddr = 0;
    unsigned int str_size = 0, sym_entry_size = 0;
    unsigned int rel_vaddr = 0, rel_size = 0, rel_entry_size = sizeof(elf32_rel_t);
    unsigned int plt_rel_vaddr = 0, plt_rel_size = 0, plt_rel_type = 0;
    unsigned int needed_count = 0;
    unsigned int init_vaddr = 0, init_array_vaddr = 0, init_array_size = 0;

    elf32_dyn_t* dyn = (elf32_dyn_t*)(load_bias + dynamic_vaddr);
    unsigned int dynamic_entries = dynamic_size / sizeof(elf32_dyn_t);
    int saw_null = 0;
    for (unsigned int i = 0; i < dynamic_entries; i++) {
        switch (dyn[i].tag) {
            case ELF_DT_NULL: saw_null = 1; i = dynamic_entries; break;
            case ELF_DT_NEEDED:
                if (!allow_needed) return -1;
                needed_count++;
                break;
            case ELF_DT_HASH: hash_vaddr = dyn[i].value; break;
            case ELF_DT_SYMTAB: sym_vaddr = dyn[i].value; break;
            case ELF_DT_STRTAB: str_vaddr = dyn[i].value; break;
            case ELF_DT_STRSZ: str_size = dyn[i].value; break;
            case ELF_DT_SYMENT: sym_entry_size = dyn[i].value; break;
            case ELF_DT_REL: rel_vaddr = dyn[i].value; break;
            case ELF_DT_RELSZ: rel_size = dyn[i].value; break;
            case ELF_DT_RELENT: rel_entry_size = dyn[i].value; break;
            case ELF_DT_JMPREL: plt_rel_vaddr = dyn[i].value; break;
            case ELF_DT_PLTRELSZ: plt_rel_size = dyn[i].value; break;
            case ELF_DT_PLTREL: plt_rel_type = dyn[i].value; break;
            case ELF_DT_INIT: init_vaddr = dyn[i].value; break;
            case ELF_DT_INIT_ARRAY: init_array_vaddr = dyn[i].value; break;
            case ELF_DT_INIT_ARRAYSZ: init_array_size = dyn[i].value; break;
            default: break;
        }
    }
    if (!saw_null || !hash_vaddr || !sym_vaddr || !str_vaddr || !str_size ||
        sym_entry_size != sizeof(elf32_sym_t) ||
        !image_range(hash_vaddr, 8, min_vaddr, max_vaddr) ||
        !image_range(sym_vaddr, sizeof(elf32_sym_t), min_vaddr, max_vaddr) ||
        !image_range(str_vaddr, str_size, min_vaddr, max_vaddr)) return -1;

    unsigned int* hash = (unsigned int*)(load_bias + hash_vaddr);
    unsigned int symbol_count = hash[1];
    if (symbol_count == 0 || sym_vaddr > max_vaddr ||
        symbol_count > (max_vaddr - sym_vaddr) / sizeof(elf32_sym_t) ||
        !image_range(sym_vaddr, symbol_count * sizeof(elf32_sym_t), min_vaddr, max_vaddr)) return -1;
    if (plt_rel_size && (plt_rel_type != ELF_DT_REL || !plt_rel_vaddr)) return -1;
    if ((init_vaddr && !image_range(init_vaddr, 1, min_vaddr, max_vaddr)) ||
        (init_array_size && (init_array_size % 4u != 0 ||
                             !image_range(init_array_vaddr, init_array_size, min_vaddr, max_vaddr))))
        return -1;

    if (next_addr) {
        unsigned int span = max_vaddr - min_vaddr;
        *next_addr = (load_base + span + 4095u) & ~4095u;
    }

    int slot = -1;
    if (table && (slot = dyn_table_add(table)) < 0) return -1;
    if (table) {
        dyn_module_t* mod = &table->modules[slot];
        mod->used = 1;
        mod->refcount = 1;
        const char* base_name = dyn_basename(mod_name);
        unsigned int ni = 0;
        while (base_name[ni] && ni < sizeof(mod->name) - 1u) {
            mod->name[ni] = base_name[ni];
            ni++;
        }
        mod->name[ni] = '\0';
        mod->load_bias = load_bias;
        mod->min_vaddr = min_vaddr;
        mod->max_vaddr = max_vaddr;
        mod->symtab = (const elf32_sym_t*)(load_bias + sym_vaddr);
        mod->sym_count = symbol_count;
        mod->strtab = (const char*)(load_bias + str_vaddr);
        mod->str_size = str_size;
        mod->hash = hash;
        if (has_tls) {
            mod->tls_image = load_bias + tls.vaddr;
            mod->tls_file_size = tls.filesz;
            mod->tls_memory_size = tls.memsz;
            mod->tls_alignment = tls.align > 1u ? tls.align : 1u;
            mod->tls_module_id = CYKOS_TLS_DSO_MODULE_BASE + (unsigned int)slot;
        }
        mod->init_func = init_vaddr ? load_bias + init_vaddr : 0;
        mod->init_array = init_array_size ? load_bias + init_array_vaddr : 0;
        mod->init_count = init_array_size / 4u;
    }
    if (out_slot) *out_slot = slot;

    const char* strtab = (const char*)(load_bias + str_vaddr);
    for (unsigned int i = 0; needed_count && i < dynamic_entries && dyn[i].tag != ELF_DT_NULL; i++) {
        if (dyn[i].tag != ELF_DT_NEEDED) continue;
        if (dyn[i].value >= str_size) return -1;
        const char* dep_name = strtab + dyn[i].value;
        if (table && dyn_find_loaded(table->modules, table->count, dep_name) >= 0) {
            continue;
        }
        if (!g_dyn_place && (!next_addr || *next_addr >= dyn_limit)) {
            return -1;
        }
        unsigned char* dep_file = (unsigned char*)0;
        unsigned int dep_size = 0;
        if (dyn_open_library_file(dep_name, &dep_file, &dep_size) != 0) {
            return -1;
        }
        unsigned int dep_base = g_dyn_place ? 0 : *next_addr;
        unsigned int dep_cap = g_dyn_place ? 0 : dyn_limit - dep_base;
        int dep_res = load_elf_et_dyn_internal(dep_name, dep_file, dep_size,
                                               (unsigned char*)dep_base, dep_cap,
                                               USER_APP_BASE, (void*)0,
                                               table, next_addr,
                                               allow_needed, has_kernel_import, (void*)0);
        dyn_file_free(dep_file, dep_size);
        if (dep_res != 0) return -1;
    }

    /* The table may have grown (moved) while dependencies loaded. */
    dyn_module_t* modules = table ? table->modules : (dyn_module_t*)0;
    unsigned int mod_cnt = table ? table->count : 0;
    if ((rel_size && !image_range(rel_vaddr, rel_size, min_vaddr, max_vaddr)) ||
        (plt_rel_size && !image_range(plt_rel_vaddr, plt_rel_size, min_vaddr, max_vaddr)) ||
        dyn_unshare_relocated(&shared, load_bias, rel_vaddr, rel_size, rel_entry_size) != 0 ||
        dyn_unshare_relocated(&shared, load_bias, plt_rel_vaddr, plt_rel_size, sizeof(elf32_rel_t)) != 0)
        return -1;
    if (resolve_elf_relocations(load_bias, min_vaddr, max_vaddr, rel_vaddr, rel_size,
                                rel_entry_size, sym_vaddr, symbol_count,
                                str_vaddr, str_size, modules, mod_cnt,
                                slot >= 0 ? CYKOS_TLS_DSO_MODULE_BASE + (unsigned int)slot : 0,
                                has_kernel_import) != 0 ||
        resolve_elf_relocations(load_bias, min_vaddr, max_vaddr, plt_rel_vaddr, plt_rel_size,
                                sizeof(elf32_rel_t), sym_vaddr, symbol_count,
                                str_vaddr, str_size, modules, mod_cnt,
                                slot >= 0 ? CYKOS_TLS_DSO_MODULE_BASE + (unsigned int)slot : 0,
                                has_kernel_import) != 0) return -1;

    if (entry_out) {
        if (!image_range(eh->entry, 1, min_vaddr, max_vaddr)) return -1;
        *entry_out = load_bias + eh->entry;
    }
    return 0;
}

static int load_dynamic_elf32(const unsigned char* file, unsigned int file_size,
                              unsigned char* load_area, unsigned int capacity,
                              unsigned int min_vaddr_limit, unsigned int* entry_out,
                              int* has_kernel_import) {
    if (has_kernel_import) *has_kernel_import = 0;
    return load_elf_et_dyn_internal("module", file, file_size, load_area, capacity,
                                    min_vaddr_limit, entry_out,
                                    (dyn_table_t*)0, (void*)0, 0,
                                    has_kernel_import, (void*)0);
}

int module_elf32_load(const unsigned char* file, unsigned int file_size,
                      void* load_area, unsigned int capacity) {
    unsigned int entry = 0;
    int has_kernel_import = 0;
    if (!file || !load_area || !capacity) return -1;
    return load_dynamic_elf32(file, file_size, (unsigned char*)load_area,
                              capacity, 0xFFFFFFFFu, &entry,
                              &has_kernel_import);
}

/* Load a fully linked ET_EXEC image at the application's fixed address range. */
int load_static_elf32(const unsigned char* file, unsigned int file_size,
                      unsigned char* load_area, unsigned int* entry_out) {
    const elf32_ehdr_t* eh = (const elf32_ehdr_t*)file;
    if (file_size < sizeof(*eh) || eh->ident[0] != 0x7F || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F' || eh->ident[4] != 1 ||
        eh->ident[5] != 1 || eh->type != ELF_ET_EXEC || eh->machine != ELF_EM_386 ||
        eh->version != 1 || eh->ehsize != sizeof(*eh) ||
        eh->phentsize != sizeof(elf32_phdr_t) || eh->phnum == 0 || eh->phnum > 32 ||
        eh->phoff > file_size || eh->phnum > (file_size - eh->phoff) / eh->phentsize) return -1;

    const elf32_phdr_t* ph = (const elf32_phdr_t*)(file + eh->phoff);
    unsigned int min_vaddr = 0xFFFFFFFFu;
    unsigned int max_vaddr = 0;
    int has_load = 0;
    int has_dynamic = 0;
    int entry_executable = 0;
    for (unsigned int i = 0; i < eh->phnum; i++) {
        if (ph[i].type == ELF_PT_DYNAMIC) has_dynamic = 1;
        if (ph[i].type != ELF_PT_LOAD) continue;
        if (ph[i].filesz > ph[i].memsz || ph[i].offset > file_size ||
            ph[i].filesz > file_size - ph[i].offset ||
            ph[i].vaddr > 0xFFFFFFFFu - ph[i].memsz) return -1;
        if (!ph[i].memsz) continue;
        has_load = 1;
        if (ph[i].vaddr < min_vaddr) min_vaddr = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > max_vaddr) max_vaddr = ph[i].vaddr + ph[i].memsz;
        if ((ph[i].flags & ELF_PF_X) && eh->entry >= ph[i].vaddr &&
            eh->entry < ph[i].vaddr + ph[i].memsz) entry_executable = 1;
    }
    if (!has_load || has_dynamic || !entry_executable || min_vaddr > USER_APP_BASE ||
        max_vaddr <= min_vaddr || max_vaddr - min_vaddr > USER_APP_MAX_SIZE) return -1;

    unsigned int load_base = (unsigned int)load_area;
    if (load_base < min_vaddr) return -1;
    unsigned int load_bias = load_base - min_vaddr;
    if (load_bias > 0xFFFFFFFFu - max_vaddr ||
        load_bias + max_vaddr > load_base + USER_APP_MAX_SIZE) return -1;

    if (zero_elf_bss(ph, eh->phnum, load_bias) != 0) return -1;
    if (copy_elf_load_segments(file, ph, eh->phnum, load_bias, (dyn_shared_t*)0) != 0) return -1;
    *entry_out = load_bias + eh->entry;
    return 0;
}

/* Checks a high-address program and returns its extent, TLS template and,
 * when it is linked against shared libraries, its dynamic section (an empty
 * PT_DYNAMIC, which cykos-high.ld always declares, means none). */
int probe_high_elf32(const vfs_file_t* app_file, unsigned int* min_vaddr_out,
                     unsigned int* max_vaddr_out, elf32_phdr_t* tls_out,
                     elf32_phdr_t* dynamic_out) {
    if (!app_file || app_file->size < sizeof(elf32_ehdr_t)) return 0;
    elf32_ehdr_t eh;
    if (vfs_read_at(app_file, 0, &eh, sizeof(eh)) != (int)sizeof(eh)) return 0;
    if (eh.ident[0] != 0x7F || eh.ident[1] != 'E' || eh.ident[2] != 'L' || eh.ident[3] != 'F' ||
        eh.ident[4] != 1 || eh.ident[5] != 1 || eh.type != ELF_ET_EXEC ||
        eh.machine != ELF_EM_386 || eh.version != 1 || eh.ehsize != sizeof(eh) ||
        eh.phentsize != sizeof(elf32_phdr_t) || eh.phnum == 0 || eh.phnum > 32 ||
        eh.phoff > app_file->size || eh.phnum > (app_file->size - eh.phoff) / eh.phentsize) {
        return 0;
    }
    elf32_phdr_t ph[32];
    unsigned int ph_bytes = eh.phnum * (unsigned int)sizeof(elf32_phdr_t);
    if (vfs_read_at(app_file, eh.phoff, ph, ph_bytes) != (int)ph_bytes) return 0;

    unsigned int min_v = 0xFFFFFFFFu;
    unsigned int max_v = 0;
    int has_load = 0;
    int entry_ok = 0;
    int has_tls = 0;
    elf32_phdr_t tls = {0};
    elf32_phdr_t dynamic = {0};
    for (unsigned int i = 0; i < eh.phnum; i++) {
        if (ph[i].type == ELF_PT_DYNAMIC && ph[i].memsz != 0) {
            if (dynamic.memsz || ph[i].memsz % sizeof(elf32_dyn_t) != 0) return 0;
            dynamic = ph[i];
        }
        /* An empty PT_TLS (a linker script that always declares one) is no TLS. */
        if (ph[i].type == ELF_PT_TLS && ph[i].memsz != 0) {
            unsigned int alignment = ph[i].align > 1u ? ph[i].align : 1u;
            if (has_tls || ph[i].filesz > ph[i].memsz ||
                ph[i].offset > app_file->size ||
                ph[i].filesz > app_file->size - ph[i].offset ||
                ph[i].vaddr > 0xFFFFFFFFu - ph[i].memsz ||
                (alignment & (alignment - 1u)) != 0 ||
                alignment > USER_HIGH_TLS_SIZE - USER_TLS_TCB_SIZE ||
                ph[i].memsz > USER_HIGH_TLS_SIZE - USER_TLS_TCB_SIZE - (alignment - 1u))
                return 0;
            tls = ph[i];
            has_tls = 1;
        }
        if (ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0) continue;
        if (ph[i].filesz > ph[i].memsz || ph[i].offset > app_file->size ||
            ph[i].filesz > app_file->size - ph[i].offset ||
            ph[i].vaddr > 0xFFFFFFFFu - ph[i].memsz) return 0;
        has_load = 1;
        if (ph[i].vaddr < min_v) min_v = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > max_v) max_v = ph[i].vaddr + ph[i].memsz;
        if ((ph[i].flags & ELF_PF_X) && eh.entry >= ph[i].vaddr &&
            eh.entry < ph[i].vaddr + ph[i].memsz) entry_ok = 1;
    }
    if (!has_load || !entry_ok) return 0;
    if (min_v < USER_HIGH_ELF_MIN || max_v <= min_v || max_v > USER_HIGH_ELF_LIMIT) return 0;
    if (dynamic.memsz && !image_range(dynamic.vaddr, dynamic.memsz, min_v, max_v)) return 0;
    if (has_tls) {
        int tls_is_loaded = 0;
        for (unsigned int i = 0; i < eh.phnum; i++) {
            if (ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0 ||
                tls.vaddr < ph[i].vaddr || tls.vaddr > ph[i].vaddr + ph[i].memsz ||
                tls.memsz > ph[i].vaddr + ph[i].memsz - tls.vaddr) continue;
            tls_is_loaded = 1;
            break;
        }
        if (!tls_is_loaded) return 0;
    }
    if (min_vaddr_out) *min_vaddr_out = min_v;
    if (max_vaddr_out) *max_vaddr_out = max_v;
    if (tls_out) *tls_out = tls;
    if (dynamic_out) *dynamic_out = dynamic;
    return 1;
}

/* Loads a high-address program into `space` (and switches to it). A program
 * linked against shared libraries gets them loaded and is relocated; the
 * libraries are recorded in `table`. */
int load_high_elf32_streaming(const vfs_file_t* app_file, paging_space_t* space,
                              unsigned int* min_vaddr_out, unsigned int* max_vaddr_out,
                              unsigned int* entry_out, unsigned int* tls_base_out,
                              dyn_table_t* table) {
    unsigned int min_v = 0, max_v = 0;
    elf32_phdr_t tls, dynamic;
    memset(&tls, 0, sizeof(tls));
    if (!probe_high_elf32(app_file, &min_v, &max_v, &tls, &dynamic)) return -1;

    elf32_ehdr_t eh;
    if (vfs_read_at(app_file, 0, &eh, sizeof(eh)) != (int)sizeof(eh)) return -1;
    elf32_phdr_t ph[32];
    unsigned int ph_bytes = eh.phnum * (unsigned int)sizeof(elf32_phdr_t);
    if (vfs_read_at(app_file, eh.phoff, ph, ph_bytes) != (int)ph_bytes) return -1;

    unsigned int alloc_start = min_v & ~4095u;
    unsigned int alloc_end = (max_v + 4095u) & ~4095u;
    if (paging_alloc_user_range(space, alloc_start, alloc_end - alloc_start) != 0) return -1;

    paging_switch_address_space(space);
    for (unsigned int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0) continue;
        memset((void*)ph[i].vaddr, 0, ph[i].memsz);
        if (ph[i].filesz > 0) {
            if (vfs_read_at(app_file, ph[i].offset, (void*)ph[i].vaddr, ph[i].filesz) != (int)ph[i].filesz) {
                return -1;
            }
        }
    }
    unsigned int tls_base = USER_HIGH_TLS_BASE;
    if (paging_alloc_user_range(space, USER_HIGH_TLS_BASE, USER_HIGH_TLS_SIZE) != 0)
        return -1;
    memset((void*)USER_HIGH_TLS_BASE, 0, USER_HIGH_TLS_SIZE);
    if (tls.memsz) {
        unsigned int alignment = tls.align > 1u ? tls.align : 1u;
        unsigned int tls_data_size = (tls.memsz + alignment - 1u) & ~(alignment - 1u);
        if (tls.filesz && vfs_read_at(app_file, tls.offset,
                (void*)USER_HIGH_TLS_BASE, tls.filesz) != (int)tls.filesz) return -1;
        tls_base += tls_data_size;
    }
    /* i386 TLS variant II: %gs:0 points at the TCB just above the TLS block.
     * tcb[1] is libc's thread pointer (0: the main thread); tcb[3] points
     * at the descriptor of the TLS template, which libc copies for each new
     * thread: { image address, image size, block size, alignment }. */
    unsigned int* tcb = (unsigned int*)tls_base;
    tcb[0] = tls_base;
    tcb[1] = 0;
    tcb[2] = tls_base;
    tcb[3] = tls_base + 16u;
    tcb[4] = tls.memsz ? tls.vaddr : 0;
    tcb[5] = tls.filesz;
    tcb[6] = tls.memsz;
    tcb[7] = tls.align > 1u ? tls.align : 1u;
    tcb[8] = 0;
    if (dynamic.memsz &&
        usercmd_link_high_program(&dynamic, min_v, max_v, &tls, table) != 0) return -1;
    if (min_vaddr_out) *min_vaddr_out = alloc_start;
    if (max_vaddr_out) *max_vaddr_out = alloc_end;
    if (entry_out) *entry_out = eh.entry;
    if (tls_base_out) *tls_base_out = tls_base;
    return 0;
}
