#ifndef _LIBGEN_H
#define _LIBGEN_H

#ifdef __cplusplus
extern "C" {
#endif

/* POSIX path components. Both may modify path and return a pointer into
 * it or to static storage. */
char* basename(char* path);
char* dirname(char* path);

#ifdef __cplusplus
}
#endif

#endif
