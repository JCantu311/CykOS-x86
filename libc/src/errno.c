#include <errno.h>
#undef errno

/* The first thread's errno; other threads keep theirs in their descriptor
 * (pthread.c defines __errno_location). */
int errno = 0;
