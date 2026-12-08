#ifndef _ALLOCA_H
#define _ALLOCA_H

#ifdef __cplusplus
extern "C" {
#endif

/* alloca(): stack allocation, freed when the calling function returns.
 * GCC implements it inline. */

#include <stddef.h>

#undef alloca
void* alloca(size_t size);
#define alloca(size) __builtin_alloca(size)

#ifdef __cplusplus
}
#endif

#endif /* _ALLOCA_H */
