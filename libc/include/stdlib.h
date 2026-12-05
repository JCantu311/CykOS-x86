#ifndef _STDLIB_H
#define _STDLIB_H

#include <stddef.h>
#include <sys/types.h>
#include <alloca.h>

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX     0x7FFF

void* malloc(size_t size);
void  free(void* ptr);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);

void  exit(int status) __attribute__((noreturn));
void  abort(void) __attribute__((noreturn));
int   atexit(void (*func)(void));
int   system(const char* command);

int   atoi(const char* nptr);
double atof(const char* nptr);
double strtod(const char* nptr, char** endptr);
float  strtof(const char* nptr, char** endptr);
long double strtold(const char* nptr, char** endptr);
long  strtol(const char* nptr, char** endptr, int base);
unsigned long strtoul(const char* nptr, char** endptr, int base);
long long strtoll(const char* nptr, char** endptr, int base);
unsigned long long strtoull(const char* nptr, char** endptr, int base);
long  atol(const char* nptr);
long long atoll(const char* nptr);
int   abs(int j);
long  labs(long j);

int   rand(void);
void  srand(unsigned int seed);

extern char** environ;
char* getenv(const char* name);
int   setenv(const char* name, const char* value, int overwrite);
int   unsetenv(const char* name);
int   putenv(char* string);
int   mkstemp(char* tmpl);
int   mkostemp(char* tmpl, int flags);
void* reallocarray(void* ptr, size_t nmemb, size_t size);
char* secure_getenv(const char* name);       /* GNU */
char* mktemp(char* tmpl);
char* realpath(const char* path, char* resolved_path);

void  qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*));
void* bsearch(const void* key, const void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*));

#define MB_CUR_MAX 1
size_t mbstowcs(wchar_t* pwcs, const char* s, size_t n);
size_t wcstombs(char* s, const wchar_t* pwcs, size_t n);
int mblen(const char* s, size_t n);
int mbtowc(wchar_t* pwc, const char* s, size_t n);
int wctomb(char* s, wchar_t wc);


/* Pseudo-terminals: posix_openpt opens /dev/ptmx; grantpt does nothing (the
 * slave belongs to the caller already); unlockpt allows the slave to be
 * opened; ptsname names it (/dev/pts/N). */
int posix_openpt(int flags);
int grantpt(int fd);
int unlockpt(int fd);
char* ptsname(int fd);
int ptsname_r(int fd, char* buf, size_t buflen);
#endif
