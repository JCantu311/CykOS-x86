#ifndef CYKOS_FILECACHE_H
#define CYKOS_FILECACHE_H

#include "paging.h"
#include "vfs.h"

/* Read-only pages of files, shared by the processes that map them: the
 * kernel's library loader maps a library's read-only segments from here, so
 * that every process using the library shares one copy. A cached range is a
 * sealed shared memory object (shm_create_pages), read from the file by the
 * first process that maps it and freed when the last mapping goes. */

/* Maps `length` bytes (a page multiple) of `file` from the page-aligned
 * `offset` at the page-aligned `address` of `space`, which must be the
 * active address space and have nothing mapped there. Bytes past the end of
 * the file read as zero. The pages are readable, executable when asked,
 * never writable. Returns 0 or a negative errno. */
int filecache_map(paging_space_t* space, const vfs_file_t* file, unsigned int offset,
                  unsigned int address, unsigned int length, int executable);

/* The file changed, was replaced or removed: later maps read it again
 * (mappings made before keep the old contents). */
void filecache_forget(const vfs_file_t* file);

#endif
