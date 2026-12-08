#ifndef _DIRENT_H
#define _DIRENT_H

#ifdef __cplusplus
extern "C" {
#endif

#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12

struct dirent {
    unsigned int d_ino;
    unsigned char d_type;
    char d_name[128];
};

typedef struct {
    struct dirent* entries;
    int count;
    int pos;
} DIR;

DIR* opendir(const char* name);
DIR* fdopendir(int fd);
int dirfd(DIR* dirp);
struct dirent* readdir(DIR* dirp);
int closedir(DIR* dirp);
void rewinddir(DIR* dirp);
int scandir(const char* dir, struct dirent*** namelist,
            int (*filter)(const struct dirent*),
            int (*compar)(const struct dirent**, const struct dirent**));
int alphasort(const struct dirent** a, const struct dirent** b);

#ifdef __cplusplus
}
#endif

#endif /* _DIRENT_H */
