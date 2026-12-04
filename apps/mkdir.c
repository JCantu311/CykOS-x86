/* mkdir - makes directories.
 *   mkdir [-p] DIR...
 * -p also makes missing parents, and does not mind if DIR exists. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static int make(const char* path, int parents) {
    if (mkdir(path, 0755) == 0) return 0;
    if (parents && errno == EEXIST) return 0;
    if (parents && errno == ENOENT) {
        char parent[512];
        snprintf(parent, sizeof(parent), "%s", path);
        char* slash = strrchr(parent, '/');
        while (slash && slash > parent && slash[1] == 0) { /* trailing slashes */
            *slash = 0;
            slash = strrchr(parent, '/');
        }
        if (slash && slash != parent) {
            *slash = 0;
            if (make(parent, 1) == 0 && mkdir(path, 0755) == 0) return 0;
        }
    }
    fprintf(stderr, "mkdir: %s: %s\n", path, strerror(errno));
    return 1;
}

int main(int argc, char** argv) {
    int parents = 0, i = 1, status = 0;
    if (i < argc && !strcmp(argv[i], "-p")) {
        parents = 1;
        i++;
    }
    if (i == argc) {
        fprintf(stderr, "usage: mkdir [-p] DIR...\n");
        return 2;
    }
    for (; i < argc; i++) status |= make(argv[i], parents);
    return status;
}
