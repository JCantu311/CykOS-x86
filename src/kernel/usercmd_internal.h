#ifndef CYKOS_USERCMD_INTERNAL_H
#define CYKOS_USERCMD_INTERNAL_H

/* Shared by usercmd.c (processes, exec, mmap, dlopen) and elfload.c (the
 * ELF loader and dynamic linker): the user address-space layout, ELF
 * definitions and each process's table of loaded modules. */

#include "vfs.h"
#include "paging.h"

#define USER_APP_BASE     0x180000  // RAM arena above the BIOS/VGA memory hole
#define USER_APP_MAX_SIZE 0x90000   // 576 KB, fixed app arena ends at 0x210000
#define USER_DYNAMIC_APP_BASE 0x300000
#define USER_DYNAMIC_APP_MAX_SIZE 0x100000
#define USER_HIGH_DYNAMIC_APP_MAX_SIZE 0x02000000u
#define USER_SHELL_STACK_BASE 0x210000
#define USER_SHELL_STACK_SIZE 0x20000
#define USER_APP_STACK_BASE 0x250000
#define USER_APP_STACK_SIZE 0x40000 // Doom and other foreground apps get a 256 KiB stack.
#define USER_APP_STACK_GUARD_SIZE 16
#define USER_APP_STACK_GUARD_VALUE 0xC7A55AFEu
#define USER_APP_HEAP_MAX_SIZE 0x1000000 // Bound app-owned heap arena to 16 MiB
#define USER_APP_HEAP_BASE 0x800000
#define USER_MMAP_BASE     0x1800000u
#define USER_MMAP_LIMIT    0x2000000u
#define USER_DEVICE_MAP_BASE  0x40000000u /* framebuffer mappings of ordinary apps */
#define USER_DEVICE_MAP_LIMIT 0x50000000u
#define USER_SHM_MAP_BASE  0x50000000u /* shared memory mappings of ordinary apps */
#define USER_SHM_MAP_LIMIT 0x5C000000u
#define USER_HIGH_ELF_MIN  0x04000000u
#define USER_HIGH_ELF_LIMIT 0x30000000u
/* mmap, shared memory and framebuffer mappings of high-address programs
 * (about 2 GiB); their heap may grow from the end of the ELF up to here. */
#define USER_HIGH_MMAP_BASE 0x40000000u
/* The mmap window runs past the TLS block and main stack (whose places
 * libc's pthread.c knows) to the end of user space; the hole scan steps
 * over them. */
#define USER_HIGH_MMAP_LIMIT 0xC0000000u
#define USER_HIGH_STACK_BASE 0x5F000000u
#define USER_HIGH_STACK_SIZE 0x00100000u /* 1 MiB stack for large toolchains (GCC) */
#define USER_HIGH_TLS_BASE 0x5EFF0000u
#define USER_HIGH_TLS_SIZE 0x00010000u
#define USER_TLS_TCB_SIZE 36u   /* TCB words, TLS template descriptor, and DTV */
#define USER_APP_FILE_MAX  0x2000000  // Lift binary file limit to 32 MiB
#define USER_HIGH_FILE_MAX 0x10000000 // High ELFs are streamed by segment, never staged whole

#define ELF_ET_DYN        3
#define ELF_ET_EXEC       2
#define ELF_EM_386        3
#define ELF_PT_LOAD       1
#define ELF_PT_DYNAMIC    2
#define ELF_PT_TLS        7
#define ELF_PF_X          1
#define ELF_PF_W          2
#define ELF_DT_NULL       0
#define ELF_DT_NEEDED     1
#define ELF_DT_HASH       4
#define ELF_DT_STRTAB     5
#define ELF_DT_SYMTAB     6
#define ELF_DT_STRSZ      10
#define ELF_DT_SYMENT     11
#define ELF_DT_REL        17
#define ELF_DT_RELSZ      18
#define ELF_DT_RELENT     19
#define ELF_DT_PLTREL     20
#define ELF_DT_JMPREL     23
#define ELF_DT_PLTRELSZ   2
#define ELF_DT_INIT       12
#define ELF_DT_INIT_ARRAY 25
#define ELF_DT_INIT_ARRAYSZ 27
#define ELF_SHN_UNDEF     0
#define ELF_SHN_ABS       0xFFF1
#define ELF_STB_WEAK      2
#define ELF_R_386_NONE    0
#define ELF_R_386_32      1
#define ELF_R_386_PC32    2
#define ELF_R_386_COPY    5
#define ELF_R_386_GLOB_DAT 6
#define ELF_R_386_JMP_SLOT 7
#define ELF_R_386_RELATIVE 8
#define ELF_R_386_TLS_TPOFF 14
#define ELF_R_386_TLS_DTPMOD32 35
#define ELF_R_386_TLS_TPOFF32 37
#define ELF_R_386_TLS_DTPOFF32 36
#define ELF_STT_TLS 6

typedef struct __attribute__((packed)) {
    unsigned char ident[16];
    unsigned short type;
    unsigned short machine;
    unsigned int version;
    unsigned int entry;
    unsigned int phoff;
    unsigned int shoff;
    unsigned int flags;
    unsigned short ehsize;
    unsigned short phentsize;
    unsigned short phnum;
    unsigned short shentsize;
    unsigned short shnum;
    unsigned short shstrndx;
} elf32_ehdr_t;

typedef struct __attribute__((packed)) {
    unsigned int type;
    unsigned int offset;
    unsigned int vaddr;
    unsigned int paddr;
    unsigned int filesz;
    unsigned int memsz;
    unsigned int flags;
    unsigned int align;
} elf32_phdr_t;

typedef struct __attribute__((packed)) {
    unsigned int tag;
    unsigned int value;
} elf32_dyn_t;

typedef struct __attribute__((packed)) {
    unsigned int offset;
    unsigned int info;
} elf32_rel_t;

typedef struct __attribute__((packed)) {
    unsigned int name;
    unsigned int value;
    unsigned int size;
    unsigned char info;
    unsigned char other;
    unsigned short shndx;
} elf32_sym_t;

typedef struct {
    int used;
    int refcount;
    char name[64];
    unsigned int load_bias;
    unsigned int min_vaddr;
    unsigned int max_vaddr;
    const elf32_sym_t* symtab;
    unsigned int sym_count;
    const char* strtab;
    unsigned int str_size;
    const unsigned int* hash;
    unsigned int tls_image;
    unsigned int tls_file_size;
    unsigned int tls_memory_size;
    unsigned int tls_alignment;
    unsigned int tls_module_id;
    /* Constructors, run by libc through SYS_DL_INIT_NEXT: DT_INIT, then
     * DT_INIT_ARRAY. init_next counts the ones handed out so far. */
    unsigned int init_func;
    unsigned int init_array;
    unsigned int init_count;
    unsigned int init_next;
} dyn_module_t;

/* A process's loaded modules (the program first when it has a dynamic
 * section, then its libraries); the index + CYKOS_TLS_DSO_MODULE_BASE is a
 * library's TLS module id. Grows as needed (kernel heap); one owner each. */
typedef struct {
    dyn_module_t* modules;
    unsigned int count;
    unsigned int capacity;
} dyn_table_t;

/* Set while loading is to stop (Ctrl+C); the loader checks it in long loops. */
extern volatile int g_usercmd_cancel_requested;

/* When set, each module (and each dependency) gets its own region from this
 * function instead of the next address of a fixed arena. */
extern unsigned int (*g_dyn_place)(unsigned int span);

int image_range(unsigned int vaddr, unsigned int length,
                unsigned int min_vaddr, unsigned int max_vaddr);
int dyn_table_add(dyn_table_t* t);
void dyn_table_free(dyn_table_t* t);
int dyn_table_copy(dyn_table_t* to, const dyn_table_t* from);
int dyn_lookup_in_module(const dyn_module_t* mod, const char* name, unsigned int* out_addr);
int dyn_lookup_global(const dyn_module_t* modules, unsigned int module_count,
                      const char* name, unsigned int* out_addr);
int dyn_find_loaded(const dyn_module_t* modules, unsigned int module_count, const char* name);
int dyn_open_library_file(const char* name, unsigned char** out_buf, unsigned int* out_size);
void dyn_file_free(unsigned char* file, unsigned int size);
int resolve_elf_relocations(unsigned int load_bias,
                            unsigned int min_vaddr, unsigned int max_vaddr,
                            unsigned int rel_vaddr, unsigned int rel_size,
                            unsigned int rel_entry_size,
                            unsigned int sym_vaddr, unsigned int sym_count,
                            unsigned int str_vaddr, unsigned int str_size,
                            const dyn_module_t* modules, unsigned int module_count,
                            unsigned int module_id,
                            int* has_kernel_import);
int load_elf_et_dyn_internal(const char* mod_name,
                             const unsigned char* file, unsigned int file_size,
                             unsigned char* load_area, unsigned int capacity,
                             unsigned int min_vaddr_limit, unsigned int* entry_out,
                             dyn_table_t* table,
                             unsigned int* next_addr, int allow_needed,
                             int* has_kernel_import, int* out_slot);
int load_static_elf32(const unsigned char* file, unsigned int file_size,
                      unsigned char* load_area, unsigned int* entry_out);
int probe_high_elf32(const vfs_file_t* app_file, unsigned int* min_vaddr_out,
                     unsigned int* max_vaddr_out, elf32_phdr_t* tls_out,
                     elf32_phdr_t* dynamic_out);
int load_high_elf32_streaming(const vfs_file_t* app_file, paging_space_t* space,
                              unsigned int* min_vaddr_out, unsigned int* max_vaddr_out,
                              unsigned int* entry_out, unsigned int* tls_base_out,
                              dyn_table_t* table);

/* Loads the shared libraries a high-address program needs and relocates it
 * (usercmd.c; it records them in the current process). */
int usercmd_link_high_program(const elf32_phdr_t* dynamic, unsigned int min_v,
                              unsigned int max_v, const elf32_phdr_t* tls,
                              dyn_table_t* table);

#endif
