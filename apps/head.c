/* head and tail - the first or last lines of files.
 *   head [-n N] [FILE...]     tail [-n N] [FILE...]
 * N defaults to 10. Built twice: as HEAD.BIN and, with -DTAIL, as TAIL.BIN
 * (tail.c includes this file). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef TAIL
#define NAME "tail"
#else
#define NAME "head"
#endif

static int run(FILE* f, long n) {
#ifndef TAIL
    int c;
    long lines = 0;
    while (lines < n && (c = getc(f)) != EOF) {
        putchar(c);
        if (c == '\n') lines++;
    }
    return 0;
#else
    /* Keep the last n lines in a ring. */
    if (n <= 0) return 0;
    char** ring = (char**)calloc((size_t)n, sizeof(char*));
    if (!ring) return 1;
    long count = 0;
    char* line = 0;
    size_t cap = 0;
    ssize_t len;
    while ((len = getline(&line, &cap, f)) >= 0) {
        free(ring[count % n]);
        ring[count % n] = strdup(line);
        count++;
    }
    free(line);
    long first = count > n ? count - n : 0;
    for (long i = first; i < count; i++) {
        fputs(ring[i % n] ? ring[i % n] : "", stdout);
        free(ring[i % n]);
    }
    free(ring);
    return 0;
#endif
}

int main(int argc, char** argv) {
    long n = 10;
    int i = 1, status = 0;
    if (i + 1 < argc && !strcmp(argv[i], "-n")) {
        n = atol(argv[i + 1]);
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] >= '0' && argv[i][1] <= '9') {
        n = atol(argv[i] + 1);
        i++;
    }
    if (i == argc) return run(stdin, n);
    for (int first = i; i < argc; i++) {
        FILE* f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, NAME ": %s: %s\n", argv[i], strerror(errno));
            status = 1;
            continue;
        }
        if (argc - first > 1) printf("%s==> %s <==\n", i > first ? "\n" : "", argv[i]);
        status |= run(f, n);
        fclose(f);
    }
    return status;
}
