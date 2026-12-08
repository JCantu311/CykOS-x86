#include <libgen.h>
#include <string.h>

char* basename(char* path) {
    if (!path || !*path) return (char*)".";
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') path[--len] = '\0';
    char* slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

char* dirname(char* path) {
    if (!path || !*path) return (char*)".";
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;      /* trailing slashes */
    while (len > 0 && path[len - 1] != '/') len--;      /* the last component */
    if (len == 0) return (char*)".";
    while (len > 1 && path[len - 1] == '/') len--;      /* slashes before it */
    path[len] = '\0';
    return path;
}
