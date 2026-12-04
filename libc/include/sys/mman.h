#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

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

#define MAP_FAILED ((void*)-1)

#define MFD_CLOEXEC 0x0001u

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

#endif /* _SYS_MMAN_H */
