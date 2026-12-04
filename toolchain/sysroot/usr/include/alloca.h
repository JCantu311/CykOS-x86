#ifndef _ALLOCA_H
#define _ALLOCA_H

/* alloca(): stack allocation, freed when the calling function returns.
 * GCC implements it inline. */

#include <stddef.h>

#undef alloca
void* alloca(size_t size);
#define alloca(size) __builtin_alloca(size)

#endif /* _ALLOCA_H */
