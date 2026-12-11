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
/* A nameless object of `pages` zeroed user frames, referenced by the
 * caller, reached only by mapping it (the file cache): it has no size limit
 * and no read or write through descriptors. */
int shm_create_pages(unsigned int pages, int* id_out);
/* From now on the object is never mapped writable (mprotect refuses too). */
void shm_seal(int id);
/* memfd seals, as Linux's F_SEAL_*: no more seals, no shrinking, no
 * growing, no writing (write, writable mappings). Objects start with
 * SHM_SEAL_SEAL; memfd_create(MFD_ALLOW_SEALING) clears it. Adding
 * SHM_SEAL_WRITE fails with -EBUSY while a mapping may write. */
#define SHM_SEAL_SEAL   0x1u
#define SHM_SEAL_SHRINK 0x2u
#define SHM_SEAL_GROW   0x4u
#define SHM_SEAL_WRITE  0x8u
#define SHM_SEALS_ALL   0xFu
int shm_add_seals(int id, unsigned int seals);
int shm_get_seals(int id);
void shm_allow_sealing(int id);
/* mprotect gave write access to part of [start, end): F_SEAL_WRITE must
 * then wait for the mapping to go. */
void shm_range_made_writable(paging_space_t* space, unsigned int start, unsigned int end);
/* A number that differs between objects that used the same id. */
unsigned int shm_serial(int id);
/* Whether a sealed object is mapped anywhere in [start, end) of `space`. */
int shm_range_sealed(paging_space_t* space, unsigned int start, unsigned int end);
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
