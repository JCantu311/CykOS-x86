#ifndef _STDBOOL_H
#define _STDBOOL_H

/* bool, true and false are keywords in C++ and C23. */
#if !defined(__cplusplus) && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 202311L)
#define bool  _Bool
#define true  1
#define false 0
#endif
#define __bool_true_false_are_defined 1

#endif
