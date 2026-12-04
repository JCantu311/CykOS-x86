/* grep - prints the lines that contain a text.
 *   grep [-i] [-v] [-n] [-c] [-F] PATTERN [FILE...]
 * PATTERN is a plain string, or a shell-style pattern if it contains * ? or
 * [ (matched anywhere in the line). -i ignores case, -v prints the lines
 * that do not match, -n numbers them, -c only counts them. Exits 0 if a line
 * matched, 1 if none, 2 on errors. */
#include <ctype.h>
#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ignore_case, invert, number, count_only, fixed;
static const char* pattern;
static char* glob; /* "*PATTERN*" for shell-style patterns */

static int contains(const char* line, const char* text) {
    if (!ignore_case) return strstr(line, text) != 0;
    size_t n = strlen(text);
    for (const char* p = line; *p; p++)
        if (!strncasecmp(p, text, n)) return 1;
    return n == 0;
}

static int matches(const char* line) {
    if (glob) return fnmatch(glob, line, ignore_case ? FNM_CASEFOLD : 0) == 0;
    return contains(line, pattern);
}

static long search(FILE* f, const char* name, int show_name) {
    char* line = 0;
    size_t cap = 0;
    ssize_t len;
    long lineno = 0, hits = 0;
    while ((len = getline(&line, &cap, f)) >= 0) {
        lineno++;
        if (len && line[len - 1] == '\n') line[--len] = 0;
        if (matches(line) == invert) continue;
        hits++;
        if (count_only) continue;
        if (show_name) printf("%s:", name);
        if (number) printf("%ld:", lineno);
        printf("%s\n", line);
    }
    free(line);
    if (count_only) {
        if (show_name) printf("%s:", name);
        printf("%ld\n", hits);
    }
    return hits;
}

int main(int argc, char** argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (const char* o = argv[i] + 1; *o; o++) {
            if (*o == 'i') ignore_case = 1;
            else if (*o == 'v') invert = 1;
            else if (*o == 'n') number = 1;
            else if (*o == 'c') count_only = 1;
            else if (*o == 'F') fixed = 1;
            else {
                fprintf(stderr, "usage: grep [-i] [-v] [-n] [-c] [-F] PATTERN [FILE...]\n");
                return 2;
            }
        }
    if (i == argc) {
        fprintf(stderr, "usage: grep [-i] [-v] [-n] [-c] [-F] PATTERN [FILE...]\n");
        return 2;
    }
    pattern = argv[i++];
    if (!fixed && strpbrk(pattern, "*?[")) {
        glob = (char*)malloc(strlen(pattern) + 3);
        if (glob) sprintf(glob, "*%s*", pattern);
    }
    long hits = 0;
    int errors = 0;
    if (i == argc) {
        hits = search(stdin, "(standard input)", 0);
    } else {
        int many = argc - i > 1;
        for (; i < argc; i++) {
            FILE* f = fopen(argv[i], "r");
            if (!f) {
                fprintf(stderr, "grep: %s: %s\n", argv[i], strerror(errno));
                errors = 1;
                continue;
            }
            hits += search(f, argv[i], many);
            fclose(f);
        }
    }
    return errors ? 2 : hits ? 0 : 1;
}
