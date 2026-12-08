#ifndef _FNMATCH_H
#define _FNMATCH_H

#ifdef __cplusplus
extern "C" {
#endif

/* Shell-style pattern matching (POSIX fnmatch). */

#define FNM_NOMATCH      1

#define FNM_NOESCAPE     0x02   /* backslash is an ordinary character */
#define FNM_PATHNAME     0x01   /* '/' is matched only by a literal '/' */
#define FNM_PERIOD       0x04   /* a leading '.' must be matched literally */
#define FNM_LEADING_DIR  0x08   /* GNU: also match if the pattern matches a leading directory */
#define FNM_CASEFOLD     0x10   /* GNU: ignore case */
#define FNM_FILE_NAME    FNM_PATHNAME
#define FNM_IGNORECASE   FNM_CASEFOLD

int fnmatch(const char* pattern, const char* string, int flags);

#ifdef __cplusplus
}
#endif

#endif /* _FNMATCH_H */
