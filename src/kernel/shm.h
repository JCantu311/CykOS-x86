#ifndef CYKOS_SHM_H
#define CYKOS_SHM_H

#include "paging.h"

/* Shared memory objects: /dev/shm/NAME (shm_open), memfd_create and
 * mmap(MAP_SHARED | MAP_ANONYMOUS). An object is a list of page frames; it
 * lives while it has a name, an open descriptor or a mapping. Functions
 * return 0 or a negative errno; objects are identified by an index. */

#define SHM_NAME_MAX 32            /* bytes, including the terminator */
#define SHM_SIZE_MAX 0x4000000u    /* 64 MiB per object */

#define SHM_OPEN_CREATE    1
#define SHM_OPEN_EXCLUSIVE 2
#define SHM_OPEN_TRUNCATE  4

/* `name` is the part after /dev/shm/. `access` is CYK_PERMISSION_READ and/or
 * CYK_PERMISSION_WRITE; `mode` applies when the object is created. On
 * success the caller holds a reference (see shm_unref). */
int shm_open_name(const char* name, int flags, unsigned int access, unsigned int mode, int* id_out);
int shm_unlink_name(const char* name);
/* A new nameless object of `size` bytes, referenced by the caller. */
int shm_create_anonymous(unsigned int size, int* id_out);
void shm_ref(int id);
void shm_unref(int id);

unsigned int shm_size(int id);
void shm_stat(int id, unsigned int* mode, unsigned int* uid, unsigned int* gid);
/* Resizes the object; new bytes read as zero. Shrinking below a page that is
 * still mapped somewhere fails with -EBUSY. */
int shm_truncate(int id, unsigned int size);
/* Copies between the object and kernel-accessible memory (the current
 * process's user memory during a system call); returns bytes copied. */
int shm_read(int id, unsigned int offset, void* buffer, unsigned int length);
int shm_write(int id, unsigned int offset, const void* buffer, unsigned int length);

/* Maps `length` bytes from page-aligned `offset` at `address` (free, above
 * 32 MiB) in `space`. -ENXIO when the range is beyond the object's size. */
int shm_map(paging_space_t* space, int id, unsigned int address, unsigned int offset,
            unsigned int length, int writable);

/* Hooks for paging.c: user pages in [start, end) were unmapped, a space is
 * being destroyed, or `dst` was cloned from `src` (fork). */
void shm_space_unmapped(paging_space_t* space, unsigned int start, unsigned int end);
void shm_space_destroyed(paging_space_t* space);
int shm_space_cloned(paging_space_t* src, paging_space_t* dst);

#endif
