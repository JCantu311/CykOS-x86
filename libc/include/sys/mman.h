#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <sys/types.h>

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS
#define MAP_FILE      0        /* the default: kept for older programs */

#define MAP_NORESERVE 0x4000   /* accepted; memory is always reserved */
#define MAP_STACK     0x20000  /* accepted */

#define MAP_FAILED ((void*)-1)

/* msync */
#define MS_ASYNC      1
#define MS_INVALIDATE 2
#define MS_SYNC       4

/* madvise: MADV_DONTNEED zeroes private pages; the rest are hints. */
#define MADV_NORMAL     0
#define MADV_RANDOM     1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED   3
#define MADV_DONTNEED   4
#define MADV_FREE       8
#define MADV_DONTFORK   10
#define MADV_DOFORK     11
#define MADV_HUGEPAGE   14
#define MADV_NOHUGEPAGE 15
#define MADV_DONTDUMP   16
#define MADV_DODUMP     17

#define POSIX_MADV_NORMAL     MADV_NORMAL
#define POSIX_MADV_RANDOM     MADV_RANDOM
#define POSIX_MADV_SEQUENTIAL MADV_SEQUENTIAL
#define POSIX_MADV_WILLNEED   MADV_WILLNEED
#define POSIX_MADV_DONTNEED   MADV_DONTNEED

#define MCL_CURRENT 1
#define MCL_FUTURE  2

#define MFD_CLOEXEC 0x0001u
#define MFD_ALLOW_SEALING 0x0002u   /* fcntl(F_ADD_SEALS) may seal it */

/* MAP_SHARED mappings of shared memory objects (shm_open, memfd_create) or
 * of anonymous memory, which forked children then share. Mappings of
 * regular files are copies of the file: MAP_PRIVATE ones, and MAP_SHARED
 * ones without PROT_WRITE (these do not see later changes to the file);
 * writable shared mappings of files fail with ENODEV. */
void* mmap(void* addr, size_t length, int prot, int flags, int fd, long offset);
int munmap(void* addr, size_t length);
int shm_open(const char* name, int oflag, mode_t mode);
int shm_unlink(const char* name);
int memfd_create(const char* name, unsigned int flags);
/* PROT_NONE pages fault on access; read-only pages fault on writes. Every
 * page is executable: CykOS runs without PAE and so without an NX bit. */
int mprotect(void* addr, size_t length, int prot);
int madvise(void* addr, size_t length, int advice);
int posix_madvise(void* addr, size_t length, int advice);
/* Memory is never paged out: msync and the locking calls only check
 * their arguments. */
int msync(void* addr, size_t length, int flags);
int mlock(const void* addr, size_t length);
int munlock(const void* addr, size_t length);
int mlockall(int flags);
int munlockall(void);
/* Every mapped page is resident: vec gets 1 per page, or ENOMEM when part
 * of the range is not mapped. */
int mincore(void* addr, size_t length, unsigned char* vec);

#ifdef __cplusplus
}
#endif

#endif /* _SYS_MMAN_H */
