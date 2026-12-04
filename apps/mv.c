/* mv: rename files and directories.
 *   mv SOURCE DEST            rename SOURCE to DEST (DEST may be a directory)
 *   mv SOURCE... DIRECTORY    move each SOURCE into DIRECTORY */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static int is_dir(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char* base_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

static int move(const char* from, const char* to) {
    char target[512];
    if (is_dir(to)) {
        snprintf(target, sizeof(target), "%s%s%s", to,
                 to[strlen(to) - 1] == '/' ? "" : "/", base_name(from));
        to = target;
    }
    if (rename(from, to) != 0) {
        fprintf(stderr, "mv: cannot move '%s' to '%s': %s\n", from, to, strerror(errno));
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    int first = 1;
    if (first < argc && (!strcmp(argv[first], "-f") || !strcmp(argv[first], "--"))) first++;
    if (argc - first < 2) {
        fprintf(stderr, "usage: mv SOURCE DEST\n       mv SOURCE... DIRECTORY\n");
        return 2;
    }
    const char* dest = argv[argc - 1];
    if (argc - first > 2 && !is_dir(dest)) {
        fprintf(stderr, "mv: target '%s' is not a directory\n", dest);
        return 1;
    }
    int status = 0;
    for (int i = first; i < argc - 1; i++) status |= move(argv[i], dest);
    return status;
}
