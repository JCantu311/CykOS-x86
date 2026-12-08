#ifndef _MALLOC_H
#define _MALLOC_H

/* The C allocation functions, plus the GNU malloc_usable_size(). */
#include <stddef.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The number of bytes usable in the block PTR (from malloc, calloc or
 * realloc), which is at least the size requested; 0 when PTR is NULL. */
size_t malloc_usable_size(void* ptr);
void* memalign(size_t alignment, size_t size);
void* valloc(size_t size);

#ifdef __cplusplus
}
#endif

#endif /* _MALLOC_H */
