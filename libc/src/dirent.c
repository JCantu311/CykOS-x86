#include <dirent.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include "syscall.h"

#define DIR_MAX_ENTRIES 128

DIR* opendir(const char* name) {
    if (!name || !name[0]) {
        errno = ENOENT;
        return (void*)0;
    }
    struct dirent* buf = (struct dirent*)calloc(DIR_MAX_ENTRIES, sizeof(struct dirent));
    if (!buf) {
        errno = ENOMEM;
        return (void*)0;
    }
    int count = __syscall3(SYS_LISTDIR, (int)name, (int)buf, DIR_MAX_ENTRIES);
    if (count < 0) {
        free(buf);
        errno = ENOENT;
        return (void*)0;
    }
    DIR* d = (DIR*)malloc(sizeof(DIR));
    if (!d) {
        free(buf);
        errno = ENOMEM;
        return (void*)0;
    }
    d->entries = buf;
    d->count = count;
    d->pos = 0;
    return d;
}

struct dirent* readdir(DIR* dirp) {
    if (!dirp || !dirp->entries || dirp->pos >= dirp->count) {
        return (void*)0;
    }
    return &dirp->entries[dirp->pos++];
}

int closedir(DIR* dirp) {
    if (!dirp) {
        errno = EBADF;
        return -1;
    }
    if (dirp->entries) free(dirp->entries);
    free(dirp);
    return 0;
}

void rewinddir(DIR* dirp) {
    if (dirp) dirp->pos = 0;
}

/* Reads directory DIR into a new array of entries for which FILTER (if
 * given) returns nonzero, sorted with COMPAR (if given). */
int scandir(const char* dir, struct dirent*** namelist,
            int (*filter)(const struct dirent*),
            int (*compar)(const struct dirent**, const struct dirent**)) {
    DIR* d = opendir(dir);
    if (!d) return -1;
    struct dirent** list = NULL;
    int count = 0, capacity = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (filter && !filter(ent)) continue;
        if (count == capacity) {
            int grown = capacity ? capacity * 2 : 16;
            struct dirent** bigger = realloc(list, (size_t)grown * sizeof(*list));
            if (!bigger) goto fail;
            list = bigger;
            capacity = grown;
        }
        struct dirent* copy = malloc(sizeof(*copy));
        if (!copy) goto fail;
        memcpy(copy, ent, sizeof(*copy));
        list[count++] = copy;
    }
    closedir(d);
    if (compar && count > 1)
        qsort(list, (size_t)count, sizeof(*list), (int (*)(const void*, const void*))compar);
    *namelist = list;
    return count;
fail:
    while (count > 0) free(list[--count]);
    free(list);
    closedir(d);
    errno = ENOMEM;
    return -1;
}

int alphasort(const struct dirent** a, const struct dirent** b) {
    return strcoll((*a)->d_name, (*b)->d_name);
}
