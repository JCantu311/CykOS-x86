#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include "syscall.h"

static const char* g_dl_last_error = (void*)0;

typedef struct {
    unsigned int module;
    unsigned int offset;
} cykos_tls_index_t;

typedef struct {
    void* allocation;
    void* block;
    size_t allocation_size;
} cykos_tls_block_t;

typedef struct {
    cykos_tls_block_t blocks[CYKOS_TLS_MAX_DSO_MODULES];
} cykos_tls_dtv_t;

void* cykos_tls_get_addr(const cykos_tls_index_t* index) __asm__("___tls_get_addr");

static unsigned int* cykos_tls_current_tcb(void) {
    unsigned int* tcb;
    __asm__ volatile("movl %%gs:0, %0" : "=r"(tcb));
    return tcb;
}

void* cykos_tls_get_addr(const cykos_tls_index_t* index) {
    if (!index) return (void*)0;
    unsigned int* tcb = cykos_tls_current_tcb();
    if (!tcb) return (void*)0;

    if (index->module == CYKOS_TLS_MAIN_MODULE) {
        const unsigned int* template = (const unsigned int*)tcb[3];
        if (!template || index->offset >= template[2]) return (void*)0;
        unsigned int alignment = template[3] > 1u ? template[3] : 1u;
        unsigned int size = (template[2] + alignment - 1u) & ~(alignment - 1u);
        return (unsigned char*)tcb - size + index->offset;
    }

    if (index->module < CYKOS_TLS_DSO_MODULE_BASE ||
        index->module >= CYKOS_TLS_DSO_MODULE_BASE + CYKOS_TLS_MAX_DSO_MODULES) {
        return (void*)0;
    }
    unsigned int slot = index->module - CYKOS_TLS_DSO_MODULE_BASE;
    cykos_tls_dtv_t* dtv = (cykos_tls_dtv_t*)tcb[8];
    if (!dtv) {
        dtv = (cykos_tls_dtv_t*)mmap(NULL, 4096u, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (dtv == MAP_FAILED) return (void*)0;
        memset(dtv, 0, sizeof(*dtv));
        tcb[8] = (unsigned int)dtv;
    }
    if (!dtv->blocks[slot].block) {
        cykos_tls_module_info_t info;
        if (__syscall2(SYS_TLS_MODULE_INFO, (int)index->module, (int)&info) != 0 ||
            !info.memory_size || index->offset >= info.memory_size ||
            info.file_size > info.memory_size) return (void*)0;
        unsigned int alignment = info.alignment > sizeof(void*) ? info.alignment : sizeof(void*);
        if ((alignment & (alignment - 1u)) != 0 ||
            alignment > 4096u ||
            info.memory_size > 0xFFFFFFFFu - alignment + 1u) return (void*)0;
        size_t size = (size_t)info.memory_size + alignment - 1u;
        if (size > (size_t)-1 - 4095u) return (void*)0;
        size_t allocation_size = (size + 4095u) & ~(size_t)4095u;
        void* allocation = mmap(NULL, allocation_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (allocation == MAP_FAILED) return (void*)0;
        uintptr_t start = (uintptr_t)allocation;
        uintptr_t aligned = (start + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
        memset((void*)aligned, 0, info.memory_size);
        if (info.file_size) memcpy((void*)aligned, (const void*)info.image, info.file_size);
        dtv->blocks[slot].allocation = allocation;
        dtv->blocks[slot].block = (void*)aligned;
        dtv->blocks[slot].allocation_size = allocation_size;
    }
    return (unsigned char*)dtv->blocks[slot].block + index->offset;
}

void __cykos_tls_cleanup(void) {
    unsigned int* tcb = cykos_tls_current_tcb();
    if (!tcb || !tcb[8]) return;
    cykos_tls_dtv_t* dtv = (cykos_tls_dtv_t*)tcb[8];
    for (unsigned int i = 0; i < CYKOS_TLS_MAX_DSO_MODULES; i++) {
        if (dtv->blocks[i].allocation)
            munmap(dtv->blocks[i].allocation, dtv->blocks[i].allocation_size);
    }
    munmap(dtv, 4096u);
    tcb[8] = 0;
}

void* dlopen(const char* filename, int flags) {
    if (!filename) {
        g_dl_last_error = "dlopen: NULL filename";
        return (void*)0;
    }
    unsigned int h = (unsigned int)__syscall2(SYS_DLOPEN, (int)filename, flags);
    if (!h) {
        g_dl_last_error = "dlopen: failed to load shared library";
        return (void*)0;
    }
    g_dl_last_error = (void*)0;
    return (void*)h;
}

void* dlsym(void* handle, const char* symbol) {
    if (!symbol) {
        g_dl_last_error = "dlsym: NULL symbol";
        return (void*)0;
    }
    unsigned int addr = (unsigned int)__syscall2(SYS_DLSYM, (int)handle, (int)symbol);
    if (!addr) {
        g_dl_last_error = "dlsym: symbol not found";
        return (void*)0;
    }
    g_dl_last_error = (void*)0;
    return (void*)addr;
}

int dlclose(void* handle) {
    int res = __syscall1(SYS_DLCLOSE, (int)handle);
    if (res != 0) {
        g_dl_last_error = "dlclose: invalid handle";
    } else {
        g_dl_last_error = (void*)0;
    }
    return res;
}

char* dlerror(void) {
    char* err = (char*)g_dl_last_error;
    g_dl_last_error = (void*)0;
    return err;
}

/* The program's ELF and program headers, mapped at the start of its first
 * segment by cykos-high.ld; absent from programs linked otherwise. */
extern const Elf32_Ehdr __ehdr_start __attribute__((weak, visibility("hidden")));

static const Elf32_Phdr* program_headers(unsigned int* count) {
    const Elf32_Ehdr* eh = &__ehdr_start;
    if (!eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0) return (const Elf32_Phdr*)0;
    *count = eh->e_phnum;
    return (const Elf32_Phdr*)((const char*)eh + eh->e_phoff);
}

int dl_iterate_phdr(int (*callback)(struct dl_phdr_info* info, size_t size, void* data), void* data) {
    unsigned int count = 0;
    const Elf32_Phdr* ph = program_headers(&count);
    if (!ph) return 0;
    struct dl_phdr_info info;
    memset(&info, 0, sizeof(info));
    info.dlpi_addr = 0;
    info.dlpi_name = "";
    info.dlpi_phdr = ph;
    info.dlpi_phnum = (Elf32_Half)count;
    info.dlpi_adds = 1;
    for (unsigned int i = 0; i < count; i++)
        if (ph[i].p_type == PT_TLS && ph[i].p_memsz) info.dlpi_tls_modid = 1;
    return callback(&info, sizeof(info), data);
}

int dladdr(const void* addr, Dl_info* info) {
    unsigned int count = 0;
    const Elf32_Phdr* ph = program_headers(&count);
    if (!ph || !info) return 0;
    unsigned long a = (unsigned long)addr;
    for (unsigned int i = 0; i < count; i++) {
        if (ph[i].p_type == PT_LOAD && a >= ph[i].p_vaddr && a - ph[i].p_vaddr < ph[i].p_memsz) {
            info->dli_fname = "";
            info->dli_fbase = (void*)&__ehdr_start;
            info->dli_sname = (const char*)0;
            info->dli_saddr = (void*)0;
            return 1;
        }
    }
    return 0;
}
