/* libcykwin: reading the program metadata that CYKWIN_APP writes (an ELF
 * note in the section .cykos.app; see cykwin.h). Only the ELF header, the
 * section headers, the section names and that section are read, so it is
 * quick even for a large program. */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cykwin.h>

/* Metadata larger than this is not what CYKWIN_APP writes: ignored. */
#define APP_SECTION_MAX 65536

static int read_at(int fd, void* buf, size_t size, unsigned long offset) {
    if (lseek(fd, (off_t)offset, SEEK_SET) < 0) return -1;
    size_t done = 0;
    while (done < size) {
        ssize_t n = read(fd, (char*)buf + done, size - done);
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

/* The section's bytes, NUL-terminated, or NULL. */
static char* read_section(int fd, size_t* size_out) {
    Elf32_Ehdr eh;
    if (read_at(fd, &eh, sizeof eh, 0) < 0 || memcmp(eh.e_ident, ELFMAG, SELFMAG) ||
        eh.e_ident[EI_CLASS] != ELFCLASS32 || eh.e_shentsize != sizeof(Elf32_Shdr) || !eh.e_shnum ||
        eh.e_shstrndx >= eh.e_shnum) {
        errno = ENOEXEC;
        return 0;
    }
    Elf32_Shdr* sh = (Elf32_Shdr*)malloc((size_t)eh.e_shnum * sizeof(Elf32_Shdr));
    if (!sh) return 0;
    char* names = 0;
    char* data = 0;
    if (read_at(fd, sh, (size_t)eh.e_shnum * sizeof(Elf32_Shdr), eh.e_shoff) < 0) goto done;
    Elf32_Shdr* str = &sh[eh.e_shstrndx];
    if (str->sh_size == 0 || str->sh_size > 16u * 1024 * 1024 || !(names = (char*)malloc(str->sh_size + 1)) ||
        read_at(fd, names, str->sh_size, str->sh_offset) < 0)
        goto done;
    names[str->sh_size] = 0;
    errno = ENOENT;
    for (int i = 0; i < eh.e_shnum; i++) {
        if (sh[i].sh_name >= str->sh_size || strcmp(names + sh[i].sh_name, CYKWIN_APP_SECTION)) continue;
        if (sh[i].sh_size == 0 || sh[i].sh_size > APP_SECTION_MAX || sh[i].sh_type == SHT_NOBITS) break;
        if (!(data = (char*)malloc(sh[i].sh_size + 1))) break;
        if (read_at(fd, data, sh[i].sh_size, sh[i].sh_offset) < 0) {
            free(data);
            data = 0;
            break;
        }
        data[sh[i].sh_size] = 0;
        *size_out = sh[i].sh_size;
        break;
    }
done:
    free(names);
    free(sh);
    return data;
}

static char* copy(const char* s, size_t n) {
    char* d = (char*)malloc(n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}

/* Fills `app` from "key=value" lines; unknown keys are ignored. */
static void parse(cykwin_app_t* app, const char* text, size_t size) {
    const char* end = text + size;
    for (const char* p = text; p < end && *p;) {
        const char* nl = memchr(p, '\n', (size_t)(end - p));
        const char* line_end = nl ? nl : end;
        const char* eq = memchr(p, '=', (size_t)(line_end - p));
        if (eq) {
            size_t klen = (size_t)(eq - p), vlen = (size_t)(line_end - eq - 1);
            char** field = klen == 4 && !memcmp(p, "name", 4)       ? &app->name
                         : klen == 8 && !memcmp(p, "category", 8) ? &app->category
                         : klen == 4 && !memcmp(p, "args", 4)     ? &app->args
                                                                  : 0;
            if (field) {
                free(*field);
                *field = copy(eq + 1, vlen);
            } else if (klen == 5 && !memcmp(p, "needs", 5) && vlen == 4 && !memcmp(eq + 1, "file", 4)) {
                app->needs_file = 1;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

cykwin_app_t* cykwin_app_read(const char* path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    size_t size = 0;
    char* data = read_section(fd, &size);
    int saved = errno;
    close(fd);
    if (!data) {
        errno = saved;
        return 0;
    }
    cykwin_app_t* app = (cykwin_app_t*)calloc(1, sizeof *app);
    if (app) {
        /* The notes in the section: owner "CykOS", type CYKWIN_APP_NOTE. */
        size_t off = 0;
        while (off + sizeof(Elf32_Nhdr) <= size) {
            Elf32_Nhdr nh;
            memcpy(&nh, data + off, sizeof nh);
            size_t name_at = off + sizeof nh, desc_at = name_at + ((nh.n_namesz + 3) & ~3u);
            size_t next = desc_at + ((nh.n_descsz + 3) & ~3u);
            if (nh.n_namesz > size || nh.n_descsz > size || next > size || next <= off) break;
            if (nh.n_type == CYKWIN_APP_NOTE && nh.n_namesz == 6 && !memcmp(data + name_at, "CykOS", 6))
                parse(app, data + desc_at, nh.n_descsz);
            off = next;
        }
        app->path = copy(path, strlen(path));
        if (!app->args) app->args = copy("", 0);
        if (!app->category || !*app->category) {
            free(app->category);
            app->category = copy("Other", 5);
        }
        if (!app->name || !*app->name || !app->path || !app->args || !app->category) {
            cykwin_app_free(app);
            app = 0;
            errno = ENOENT;
        }
    }
    free(data);
    return app;
}

void cykwin_app_free(cykwin_app_t* app) {
    if (!app) return;
    free(app->path);
    free(app->name);
    free(app->category);
    free(app->args);
    free(app);
}
