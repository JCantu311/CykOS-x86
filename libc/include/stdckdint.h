#ifndef _STDCKDINT_H
#define _STDCKDINT_H

/* C23 checked integer arithmetic: each macro stores the mathematically
 * correct result, wrapped to the type of *r, and returns true if it did not
 * fit. Implemented with the compiler's overflow builtins. */

#include <stdbool.h>

#define __STDC_VERSION_STDCKDINT_H__ 202311L

#define ckd_add(r, a, b) ((bool)__builtin_add_overflow((a), (b), (r)))
#define ckd_sub(r, a, b) ((bool)__builtin_sub_overflow((a), (b), (r)))
#define ckd_mul(r, a, b) ((bool)__builtin_mul_overflow((a), (b), (r)))

#endif /* _STDCKDINT_H */
