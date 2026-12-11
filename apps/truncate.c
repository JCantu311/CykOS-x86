/* truncate - sets file sizes.
 *   truncate -s [+|-]SIZE FILE...
 * SIZE is bytes, or with a K, M or G suffix (powers of 1024). +SIZE grows
 * and -SIZE shrinks by that much. Missing files are created unless -c. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int parse_size(const char* text, long long* size, int* relative) {
    *relative = 0;
    if (*text == '+' || *text == '-') *relative = *text++ == '+' ? 1 : -1;
    char* end;
    long long value = strtoll(text, &end, 10);
    if (end == text || value < 0) return -1;
    switch (*end) {
        case 'K': case 'k': value *= 1024LL; end++; break;
        case 'M': case 'm': value *= 1024LL * 1024; end++; break;
        case 'G': case 'g': value *= 1024LL * 1024 * 1024; end++; break;
        default: break;
    }
    if (*end) return -1;
    *size = value;
    return 0;
}

int main(int argc, char** argv) {
    const char* spec = NULL;
    int no_create = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-c")) no_create = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) spec = argv[++i];
        else if (!strncmp(argv[i], "-s", 2)) spec = argv[i] + 2;
        else if (!strcmp(argv[i], "--")) { i++; break; }
        else break;
    }
    long long size;
    int relative;
    if (!spec || i >= argc || parse_size(spec, &size, &relative) != 0) {
        fprintf(stderr, "usage: truncate [-c] -s [+|-]SIZE[K|M|G] FILE...\n");
        return 2;
    }
    int status = 0;
    for (; i < argc; i++) {
        struct stat st;
        long long target = size;
        if (stat(argv[i], &st) != 0) {
            if (no_create) continue;
            int fd = open(argv[i], O_WRONLY | O_CREAT, 0644);
            if (fd < 0 || close(fd) != 0) {
                fprintf(stderr, "truncate: %s: %s\n", argv[i], strerror(errno));
                status = 1;
                continue;
            }
            st.st_size = 0;
        }
        if (relative > 0) target = st.st_size + size;
        if (relative < 0) target = st.st_size > size ? st.st_size - size : 0;
        if (target > 0x7FFFFFFFLL || truncate(argv[i], (off_t)target) != 0) {
            fprintf(stderr, "truncate: %s: %s\n", argv[i], target > 0x7FFFFFFFLL ? "too large" : strerror(errno));
            status = 1;
        }
    }
    return status;
}
