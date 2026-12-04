/* rm - removes files.
 *   rm [-r] [-f] PATH...
 * -r removes directories and what they hold; -f ignores missing files. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int recursive, force;

static int remove_path(const char* path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (force && errno == ENOENT) return 0;
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) == 0) return 0;
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (!recursive) {
        fprintf(stderr, "rm: %s: is a directory (use -r)\n", path);
        return 1;
    }
    int status = 0;
    DIR* d = opendir(path);
    if (d) {
        struct dirent* de;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char child[512];
            snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            status |= remove_path(child);
        }
        closedir(d);
    }
    if (rmdir(path) != 0) {
        fprintf(stderr, "rm: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return status;
}

int main(int argc, char** argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (const char* o = argv[i] + 1; *o; o++) {
            if (*o == 'r' || *o == 'R') recursive = 1;
            else if (*o == 'f') force = 1;
            else {
                fprintf(stderr, "usage: rm [-r] [-f] PATH...\n");
                return 2;
            }
        }
    if (i == argc && !force) {
        fprintf(stderr, "usage: rm [-r] [-f] PATH...\n");
        return 2;
    }
    int status = 0;
    for (; i < argc; i++) status |= remove_path(argv[i]);
    return status;
}
