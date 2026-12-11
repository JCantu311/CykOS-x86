#ifndef _STRING_H
#define _STRING_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
/* As in other C libraries, <string.h> also declares the <strings.h>
 * functions (bzero, strcasecmp, ...). */
#include <strings.h>

size_t strlen(const char* s);
char*  strcpy(char* dest, const char* src);
char*  strncpy(char* dest, const char* src, size_t n);
char*  strcat(char* dest, const char* src);
char*  strncat(char* dest, const char* src, size_t n);
int    strcmp(const char* s1, const char* s2);
int    strcasecmp(const char* s1, const char* s2);
int    strncasecmp(const char* s1, const char* s2, size_t n);
int    strcoll(const char* s1, const char* s2);
char*  strerror(int error_number);
int    strncmp(const char* s1, const char* s2, size_t n);
char*  strchr(const char* s, int c);
char*  strrchr(const char* s, int c);
char*  strstr(const char* haystack, const char* needle);
char*  strpbrk(const char* s, const char* accept);
size_t strspn(const char* s, const char* accept);
char*  strdup(const char* s);
char*  strndup(const char* s, size_t n);
char*  strtok(char* str, const char* delim);
char*  strtok_r(char* str, const char* delim, char** saveptr);
size_t strcspn(const char* s, const char* reject);

void*  memset(void* s, int c, size_t n);
void*  memcpy(void* dest, const void* src, size_t n);
void*  memmove(void* dest, const void* src, size_t n);
int    memcmp(const void* s1, const void* s2, size_t n);
void*  memchr(const void* s, int c, size_t n);
void*  memrchr(const void* s, int c, size_t n);   /* GNU */
char*  strchrnul(const char* s, int c);           /* GNU */
size_t strxfrm(char* dest, const char* src, size_t n);
size_t strnlen(const char* s, size_t max);
char*  stpcpy(char* dest, const char* src);
char*  stpncpy(char* dest, const char* src, size_t n);
size_t strlcpy(char* dest, const char* src, size_t size);    /* BSD */
size_t strlcat(char* dest, const char* src, size_t size);    /* BSD */
char*  strsep(char** stringp, const char* delim);            /* BSD */
char*  strcasestr(const char* haystack, const char* needle); /* GNU */
void*  memmem(const void* haystack, size_t hlen, const void* needle, size_t nlen); /* GNU */
void*  mempcpy(void* dest, const void* src, size_t n);       /* GNU */
int    strerror_r(int errnum, char* buf, size_t buflen);
char*  strsignal(int sig);
void   explicit_bzero(void* s, size_t n);

#ifdef __cplusplus
}
#endif

#endif
