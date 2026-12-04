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

#define ATEXIT_MAX 32
static void (*g_atexit_funcs[ATEXIT_MAX])(void);
static int g_atexit_count = 0;

int atexit(void (*func)(void)) {
    if (!func || g_atexit_count >= ATEXIT_MAX) return -1;
    g_atexit_funcs[g_atexit_count++] = func;
    return 0;
}

void exit(int status) {
    while (g_atexit_count > 0) {
        g_atexit_funcs[--g_atexit_count]();
    }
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

void abort(void) {
    exit(134); // SIGABRT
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
