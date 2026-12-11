#include <stdlib.h>

extern int main(int argc, char** argv, char** envp);
extern void __cykos_init_env(char** envp);

typedef void (*cykos_init_fn)(void);
extern cykos_init_fn __preinit_array_start[];
extern cykos_init_fn __preinit_array_end[];
extern cykos_init_fn __init_array_start[];
extern cykos_init_fn __init_array_end[];
extern cykos_init_fn __fini_array_start[];
extern cykos_init_fn __fini_array_end[];
extern cykos_init_fn __ctors_start[];
extern cykos_init_fn __ctors_end[];
extern cykos_init_fn __dtors_start[];
extern cykos_init_fn __dtors_end[];

static void run_init_array(cykos_init_fn* begin, cykos_init_fn* end) {
    while (begin < end) {
        if (*begin) (*begin)();
        begin++;
    }
}

static void run_fini_array(void) {
    cykos_init_fn* current = __fini_array_end;
    while (current > __fini_array_start) {
        --current;
        if (*current) (*current)();
    }
}

static void run_legacy_array(cykos_init_fn* begin, cykos_init_fn* end) {
    cykos_init_fn* current = end;
    while (current > begin) {
        cykos_init_fn fn = *--current;
        if (fn && (unsigned int)fn != 0xFFFFFFFFu) fn();
    }
}

static void run_finalizers(void) {
    run_fini_array();
    run_legacy_array(__dtors_start, __dtors_end);
}

void __cykos_run_constructors(void);   /* dlfcn.c */
void __cykos_set_progname(char* name);  /* err.c */

__attribute__((section(".entry"), used))
int _start(int argc, char** argv, char** envp) {
    if (envp) {
        __cykos_init_env(envp);
    }
    /* Registered first, so exit() runs the destructors after every
     * atexit() handler and C++ static destructor, whether the program
     * returns from main or calls exit(). */
    if (argc > 0 && argv) __cykos_set_progname(argv[0]);
    atexit(run_finalizers);
    __cykos_run_constructors();   /* shared libraries loaded with the program */
    run_init_array(__preinit_array_start, __preinit_array_end);
    run_init_array(__init_array_start, __init_array_end);
    run_legacy_array(__ctors_start, __ctors_end);
    int ret = main(argc, argv, envp ? envp : environ);
    exit(ret);
    return ret;
}
