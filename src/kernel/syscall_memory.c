/* Memory and dynamic loading system calls: brk and sbrk, mmap (anonymous,
 * shared and file mappings), munmap, mprotect, madvise, memory statistics,
 * and the dynamic linker's dlopen, dlsym, dlclose and TLS calls. */

#include "syscall.h"
#include "cykastd.h"
#include "heap.h"
#include "usercmd.h"
#include "paging.h"
#include "sched.h"
#include "vfs.h"
#include "shm.h"
#include "filecache.h"
#include <stddef.h>

#include "syscall_internal.h"

/* mmap(2) flags and protections (the Linux values the C library uses). */
#define MMAP_SHARED     0x01
#define MMAP_PRIVATE    0x02
#define MMAP_ANONYMOUS  0x20
#define MMAP_PROT_WRITE 0x2
#define MMAP_PROT_EXEC  0x4

/* A read-only mapping of a regular file from the file cache, which every
 * process mapping the same range shares. -ENODEV when the file cannot be
 * mapped so (the C library then reads it into private memory). */
static int syscall_mmap_file(unsigned int addr, unsigned int length, int prot, int flags,
                             const fd_table_t* f, unsigned int offset) {
    if (!f->entry.driver || (f->entry.attributes & 0x10) || f->pipe || f->sock || f->unix_sock ||
        f->pty || f->evfd || f->epoll || f->device || offset >= f->entry.size)
        return -ENODEV;
    if (length > 0xFFFFFFFFu - 4095u) return -ENOMEM;
    unsigned int span = (length + 4095u) & ~4095u;
    /* Placed like shared memory: an ordinary app's own mmap area lies in
     * the identity-mapped low memory, where shared pages cannot go. */
    unsigned int at;
    paging_space_t* space;
    if (usercmd_place_shared(addr, span, flags, &at, &space) != 0) return -ENODEV;
    if (filecache_map(space, &f->entry, offset, at, span, (prot & MMAP_PROT_EXEC) != 0) != 0) return -ENODEV;
    return (int)at;
}

/* mmap(2): anonymous memory (private, or shared with forked children),
 * shared memory objects, and read-only mappings of regular files (shared
 * through the file cache). Other file mappings give -ENODEV; the C library
 * reads files into private mappings itself. Returns the address or -errno. */
static int syscall_mmap(unsigned int addr, unsigned int length, int prot, int flags,
                        int fd, unsigned int offset) {
    int type = flags & 3;
    int writable = (prot & MMAP_PROT_WRITE) != 0;
    if (!length || (type != MMAP_SHARED && type != MMAP_PRIVATE)) return -EINVAL;
    if (flags & MMAP_ANONYMOUS) {
        if (type == MMAP_PRIVATE) {
            unsigned int r = usercmd_mmap(addr, length, prot, flags);
            return r == (unsigned int)-1 ? -ENOMEM : (int)r;
        }
        if (length > SHM_SIZE_MAX) return -ENOMEM;
        int id;
        int r = shm_create_anonymous(length, &id);
        if (r < 0) return r;
        r = usercmd_mmap_shared(addr, length, flags, id, 0, writable);
        shm_unref(id);   /* the mapping keeps it alive */
        return r;
    }
    if (offset & 4095u) return -EINVAL;
    int slot = syscall_find_fd_slot(usercmd_current_pid(), fd);
    if (slot < 0) return -EBADF;
    fd_table_t* f = &g_fds[slot];
    if (f->device == FD_DEVICE_ZERO)   /* the traditional way to ask for anonymous memory */
        return syscall_mmap(addr, length, prot, flags | MMAP_ANONYMOUS, -1, 0);
    unsigned int access = f->flags & OPEN_ACCMODE;
    if (!f->shm) {
        if (writable) return -ENODEV;
        if (access == OPEN_WRONLY) return -EACCES;
        return syscall_mmap_file(addr, length, prot, flags & ~MMAP_ANONYMOUS, f, offset);
    }
    if (access == OPEN_WRONLY) return -EACCES;
    int id = f->shm - 1;
    if (type == MMAP_SHARED) {
        if (writable && access != OPEN_RDWR) return -EACCES;
        return usercmd_mmap_shared(addr, length, flags, id, offset, writable);
    }
    unsigned int size = shm_size(id);
    if (offset > size || length > size - offset) return -ENXIO;
    unsigned int r = usercmd_mmap(addr, length, prot, flags);   /* a private copy */
    if (r == (unsigned int)-1) return -ENOMEM;
    (void)shm_read(id, offset, (void*)r, length);
    return (int)r;
}

void syscall_memory_call(registers_t* regs, unsigned int num,
                         unsigned int arg1, unsigned int arg2, unsigned int arg3) {
    (void)arg1, (void)arg2, (void)arg3;
    switch (num) {
        case SYS_BRK: {
            if (usercmd_is_app_started()) {
                regs->eax = usercmd_app_brk(arg1);
                break;
            }
            unsigned int current = (unsigned int)sbrk(0);
            unsigned int requested = arg1;
            if (requested >= HEAP_START_ADDR && requested <= heap_get_max_addr()) {
                int difference = (int)(requested - current);
                if (sbrk(difference) != (void*)-1) current = (unsigned int)sbrk(0);
            }
            regs->eax = current;
            break;
        }

        case SYS_SBRK: {
            void* res = usercmd_is_app_started()
                ? usercmd_app_sbrk((int)arg1)
                : sbrk((int)arg1);
            regs->eax = (unsigned int)res;
            break;
        }

        case SYS_DLOPEN: {
            const char* path = (const char*)arg1;
            char dl_path[VFS_PATH_MAX];
            if (syscall_user_string_valid(regs, path, VFS_PATH_MAX)) {
                /* A name with a slash is a path, relative to this process's directory. */
                int has_slash = 0;
                for (const char* c = path; *c; c++) has_slash |= *c == '/';
                if (has_slash && path[0] != '/' && syscall_absolute_path(path, dl_path) == 0) path = dl_path;
                regs->eax = usercmd_dlopen(path, (int)arg2);
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_TLS_MODULE_INFO: {
            cykos_tls_module_info_t* info = (cykos_tls_module_info_t*)arg2;
            if (!info || !syscall_user_range_valid(regs, arg2, sizeof(*info)) ||
                usercmd_tls_module_info(arg1, info) != 0) {
                regs->eax = (unsigned int)-1;
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_DLSYM: {
            const char* sym = (const char*)arg2;
            if (syscall_user_string_valid(regs, sym, 128)) {
                regs->eax = usercmd_dlsym((int)arg1, sym);
            } else {
                regs->eax = 0;
            }
            break;
        }

        case SYS_DLCLOSE: {
            regs->eax = (unsigned int)usercmd_dlclose((int)arg1);
            break;
        }

        case SYS_DL_INIT_NEXT:
            regs->eax = usercmd_dl_init_next();
            break;

        case SYS_MMAP: {
            regs->eax = usercmd_mmap(arg1, arg2, (int)arg3, (int)regs->esi);
            break;
        }

        case SYS_MMAP_ARGS: {
            const unsigned int* a = (const unsigned int*)arg1;
            regs->eax = (unsigned int)syscall_mmap(a[0], a[1], (int)a[2], (int)a[3], (int)a[4], a[5]);
            break;
        }

        case SYS_MUNMAP: {
            regs->eax = (unsigned int)usercmd_munmap(arg1, arg2);
            break;
        }

        case SYS_MPROTECT:
            regs->eax = (unsigned int)usercmd_mprotect(arg1, arg2, arg3);
            break;

        case SYS_MADVISE:
            regs->eax = (unsigned int)usercmd_madvise(arg1, arg2, arg3);
            break;

        case SYS_MEMINFO: {
            /* arg1 = unsigned int[2]: physical pages in all, free pages */
            unsigned int* out = (unsigned int*)arg1;
            if (!syscall_user_range_writable(regs, arg1, 2u * sizeof(unsigned int))) {
                regs->eax = (unsigned int)-EFAULT;
                break;
            }
            paging_memory_pages(&out[0], &out[1]);
            regs->eax = 0;
            break;
        }
    }
}
