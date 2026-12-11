#ifndef _DLFCN_H
#define _DLFCN_H

#ifdef __cplusplus
extern "C" {
#endif

#define RTLD_LAZY   1
#define RTLD_NOW    2
#define RTLD_NOLOAD 4   /* only return a library that is already loaded */
#define RTLD_GLOBAL 0x100
#define RTLD_LOCAL  0

#define RTLD_DEFAULT ((void*)0)

void* dlopen(const char* filename, int flags);
void* dlsym(void* handle, const char* symbol);
int dlclose(void* handle);
char* dlerror(void);

typedef struct {
    const char* dli_fname;   /* the object containing the address */
    void* dli_fbase;         /* its load address (its ELF header) */
    const char* dli_sname;   /* the nearest symbol: not known, NULL */
    void* dli_saddr;
} Dl_info;

/* Finds the program image an address lies in. */
int dladdr(const void* addr, Dl_info* info);

#ifdef __cplusplus
}
#endif

#endif /* _DLFCN_H */
