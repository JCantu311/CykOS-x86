#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <ctype.h>
#include <sys/wait.h>
#include "syscall.h"

void __stdio_exit(void);

/* malloc, free, calloc and realloc live in malloc.c. */

/* Exit handlers: atexit() and __cxa_atexit() (which C++ uses for the
 * destructors of static objects) share one list, run newest first. Blocks
 * are chained so the list has no fixed limit; the first is static so
 * atexit() works before malloc() is usable. */
#define EXIT_BLOCK_SIZE 32
struct exit_block {
    struct exit_block* prev;
    int count;
    struct {
        void (*fn)(void*);
        void* arg;
        void* dso;
        int plain;            /* registered by atexit(): takes no argument */
    } entry[EXIT_BLOCK_SIZE];
};
static struct exit_block g_exit_first;
static struct exit_block* g_exit_top = &g_exit_first;

static int exit_register(void (*fn)(void*), void* arg, void* dso, int plain) {
    if (!fn) return -1;
    if (g_exit_top->count == EXIT_BLOCK_SIZE) {
        struct exit_block* block = calloc(1, sizeof(*block));
        if (!block) return -1;
        block->prev = g_exit_top;
        g_exit_top = block;
    }
    int i = g_exit_top->count++;
    g_exit_top->entry[i].fn = fn;
    g_exit_top->entry[i].arg = arg;
    g_exit_top->entry[i].dso = dso;
    g_exit_top->entry[i].plain = plain;
    return 0;
}

int atexit(void (*func)(void)) {
    return exit_register((void (*)(void*))func, NULL, NULL, 1);
}

int __cxa_atexit(void (*func)(void*), void* arg, void* dso_handle) {
    return exit_register(func, arg, dso_handle, 0);
}

/* Run the handlers registered for dso (all of them when dso is NULL),
 * newest first. A handler may register further handlers; they run too. */
void __cxa_finalize(void* dso) {
    struct exit_block* block = g_exit_top;
    while (block) {
        int ran = 0;
        for (int i = block->count - 1; i >= 0; i--) {
            void (*fn)(void*) = block->entry[i].fn;
            if (!fn || (dso && block->entry[i].dso != dso)) continue;
            block->entry[i].fn = NULL;
            if (block->entry[i].plain) ((void (*)(void))fn)();
            else fn(block->entry[i].arg);
            ran = 1;
            break;
        }
        if (ran) {                       /* the list may have grown */
            block = g_exit_top;
            continue;
        }
        block = block->prev;
    }
}

#define QUICK_EXIT_MAX 32
static void (*g_quick_exit_funcs[QUICK_EXIT_MAX])(void);
static int g_quick_exit_count = 0;

int at_quick_exit(void (*func)(void)) {
    if (!func || g_quick_exit_count >= QUICK_EXIT_MAX) return -1;
    g_quick_exit_funcs[g_quick_exit_count++] = func;
    return 0;
}

void quick_exit(int status) {
    while (g_quick_exit_count > 0) {
        g_quick_exit_funcs[--g_quick_exit_count]();
    }
    _exit(status);
}

void _Exit(int status) {
    _exit(status);
}

void __assert_fail(const char* expression, const char* file,
                   unsigned int line, const char* function) {
    fprintf(stderr, "Assertion failed: %s, function %s, file %s, line %u\n",
            expression, function ? function : "?", file, line);
    abort();
}

void exit(int status) {
    __cxa_finalize(NULL);
    // Restore text mode only when the application actually changed modes.
    // Setting mode 0 clears the screen, so doing it unconditionally erases
    // ordinary console output from short-lived commands (for example `lua -v`).
    int graphics_mode = __syscall1(SYS_GFX_MODE, -1); // Query active video mode.
    if (graphics_mode > 0) {
        static const unsigned char text_palette[16 * 3] = {
              0,   0,   0,   0,   0, 170,   0, 170,   0,   0, 170, 170,
            170,   0,   0, 170,   0, 170, 170,  85,   0, 170, 170, 170,
             85,  85,  85,  85,  85, 255,  85, 255,  85,  85, 255, 255,
            255,  85,  85, 255,  85, 255, 255, 255,  85, 255, 255, 255
        };
        // The current mode's palette API permits replacing entries 0-15.
        // Restore the text colors explicitly before returning to text mode.
        (void)__syscall2(SYS_GFX_PALETTE, 16 << 16, (int)text_palette);
        (void)__syscall1(SYS_GFX_MODE, 0); // Restore text mode before flushing output.
    }
    __stdio_exit();   /* flush every stream, remove tmpfile()s */
    __syscall1(1, status); // SYS_EXIT
    while (1) {
        asm volatile("hlt");
    }
}

/* With CYKOS_BACKTRACE set, abort() prints the return addresses found by
 * following frame pointers (code built with -fno-omit-frame-pointer); the
 * addresses map to source lines with addr2line on the build machine. */
static void abort_backtrace(void) {
    char line[48];
    unsigned int* fp = (unsigned int*)__builtin_frame_address(0);
    write(2, "abort: backtrace:", 17);
    for (int depth = 0; fp && depth < 48; depth++) {
        unsigned int ret = fp[1];
        if (!ret) break;
        int n = snprintf(line, sizeof(line), " %#x", ret);
        write(2, line, (size_t)n);
        unsigned int* next = (unsigned int*)fp[0];
        if (next <= fp || (unsigned int)(next - fp) > 0x100000u) break;
        fp = next;
    }
    write(2, "\n", 1);
}

void abort(void) {
    if (getenv("CYKOS_BACKTRACE")) abort_backtrace();
    /* Streams are flushed, but atexit handlers and destructors do not run. */
    __stdio_exit();
    __syscall1(1, 134);   /* SYS_EXIT with 128 + SIGABRT */
    while (1) {
        asm volatile("hlt");
    }
}

int abs(int j) {
    return j < 0 ? -j : j;
}

int system(const char* command) {
    if (!command) return 1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char* argv[4];
        argv[0] = "/USR/BIN/SH.BIN";
        argv[1] = "-c";
        argv[2] = (char*)command;
        argv[3] = NULL;
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return status;
}

/* qsort: introsort. Quicksort with a median-of-three pivot, insertion sort
 * for short ranges, and heapsort if the recursion gets too deep, so the
 * worst case stays O(n log n). Not stable, as the standard allows. */
static void sort_swap(char* a, char* b, size_t size) {
    if (a == b) return;
    if (!(((uintptr_t)a | (uintptr_t)b | size) & 3u)) {
        unsigned int* x = (unsigned int*)a;
        unsigned int* y = (unsigned int*)b;
        for (size_t i = 0; i < size / 4u; i++) {
            unsigned int t = x[i];
            x[i] = y[i];
            y[i] = t;
        }
        return;
    }
    for (size_t i = 0; i < size; i++) {
        char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

typedef int (*sort_cmp_t)(const void*, const void*);

static void sort_sift(char* b, size_t root, size_t n, size_t size, sort_cmp_t cmp) {
    for (;;) {
        size_t child = 2u * root + 1u;
        if (child >= n) return;
        if (child + 1u < n && cmp(b + child * size, b + (child + 1u) * size) < 0) child++;
        if (cmp(b + root * size, b + child * size) >= 0) return;
        sort_swap(b + root * size, b + child * size, size);
        root = child;
    }
}

static void sort_heap(char* b, size_t n, size_t size, sort_cmp_t cmp) {
    for (size_t i = n / 2u; i-- > 0;) sort_sift(b, i, n, size, cmp);
    for (size_t end = n; end-- > 1u;) {
        sort_swap(b, b + end * size, size);
        sort_sift(b, 0, end, size, cmp);
    }
}

static void sort_range(char* b, size_t n, size_t size, sort_cmp_t cmp, int depth) {
    while (n > 12u) {
        if (depth-- <= 0) {
            sort_heap(b, n, size, cmp);
            return;
        }
        char* lo = b;
        char* mid = b + (n / 2u) * size;
        char* hi = b + (n - 1u) * size;
        if (cmp(mid, lo) < 0) sort_swap(mid, lo, size);
        if (cmp(hi, mid) < 0) {
            sort_swap(hi, mid, size);
            if (cmp(mid, lo) < 0) sort_swap(mid, lo, size);
        }
        /* Pivot to the front; Hoare partition around it. */
        sort_swap(b, mid, size);
        size_t i = 0, j = n;
        for (;;) {
            do i++; while (i < n && cmp(b + i * size, b) < 0);
            do j--; while (cmp(b + j * size, b) > 0);
            if (i >= j) break;
            sort_swap(b + i * size, b + j * size, size);
        }
        sort_swap(b, b + j * size, size);
        /* Recurse into the smaller side, loop on the larger. */
        size_t left = j, right = n - j - 1u;
        if (left < right) {
            sort_range(b, left, size, cmp, depth);
            b += (j + 1u) * size;
            n = right;
        } else {
            sort_range(b + (j + 1u) * size, right, size, cmp, depth);
            n = left;
        }
    }
    for (size_t i = 1; i < n; i++) {
        for (size_t k = i; k > 0 && cmp(b + (k - 1u) * size, b + k * size) > 0; k--)
            sort_swap(b + (k - 1u) * size, b + k * size, size);
    }
}

void qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
    if (nmemb <= 1 || !size) return;
    int depth = 0;
    for (size_t n = nmemb; n; n >>= 1) depth += 2;
    sort_range((char*)base, nmemb, size, compar, depth);
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*)) {
    size_t l = 0, r = nmemb;
    const char* b = (const char*)base;
    while (l < r) {
        size_t mid = l + (r - l) / 2;
        int res = compar(key, b + mid * size);
        if (res == 0) return (void*)(b + mid * size);
        if (res > 0) l = mid + 1;
        else r = mid;
    }
    return NULL;
}

long long llabs(long long j) {
    return j < 0 ? -j : j;
}

div_t div(int numer, int denom) {
    div_t r = { numer / denom, numer % denom };
    return r;
}

ldiv_t ldiv(long numer, long denom) {
    ldiv_t r = { numer / denom, numer % denom };
    return r;
}

lldiv_t lldiv(long long numer, long long denom) {
    lldiv_t r = { numer / denom, numer % denom };
    return r;
}
