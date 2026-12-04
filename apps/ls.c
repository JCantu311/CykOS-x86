/* ls - lists directories.
 *   ls [-a] [-l] [-1] [PATH...]
 * -a shows names starting with '.', -l one line per file with its mode,
 * size and date, -1 one name per line. On a terminal names are in columns
 * and directories in colour. */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int show_all, long_format, one_per_line, tty, width = 80, status;

typedef struct {
    char* name;
    struct stat st;
    int have_st;
} entry_t;

static int by_name(const void* a, const void* b) {
    return strcmp(((const entry_t*)a)->name, ((const entry_t*)b)->name);
}

static void mode_string(mode_t m, char* out) {
    out[0] = S_ISDIR(m) ? 'd' : '-';
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) out[1 + i] = (m & (0400 >> i)) ? rwx[i] : '-';
    out[10] = 0;
}

static void print_name(const entry_t* e) {
    int dir = e->have_st && S_ISDIR(e->st.st_mode);
    if (tty && dir) printf("\033[1;34m%s\033[0m/", e->name);
    else if (tty && e->have_st && (e->st.st_mode & 0111)) printf("\033[1;32m%s\033[0m", e->name);
    else printf("%s%s", e->name, dir && !tty ? "" : "");
}

static int shown_width(const entry_t* e) {
    return (int)strlen(e->name) + (tty && e->have_st && S_ISDIR(e->st.st_mode) ? 1 : 0);
}

static void list(entry_t* entries, int n) {
    qsort(entries, (size_t)n, sizeof(entry_t), by_name);
    if (long_format) {
        for (int i = 0; i < n; i++) {
            char mode[11] = "??????????", when[32] = "";
            if (entries[i].have_st) {
                mode_string(entries[i].st.st_mode, mode);
                struct tm tm;
                time_t t = entries[i].st.st_mtime;
                localtime_r(&t, &tm);
                strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &tm);
            }
            printf("%s %4u %4u %9ld %s ", mode, entries[i].have_st ? (unsigned)entries[i].st.st_uid : 0,
                   entries[i].have_st ? (unsigned)entries[i].st.st_gid : 0,
                   entries[i].have_st ? (long)entries[i].st.st_size : 0L, when);
            print_name(&entries[i]);
            putchar('\n');
        }
        return;
    }
    if (one_per_line || !tty) {
        for (int i = 0; i < n; i++) {
            print_name(&entries[i]);
            putchar('\n');
        }
        return;
    }
    /* Columns, filled top to bottom. */
    int widest = 1;
    for (int i = 0; i < n; i++)
        if (shown_width(&entries[i]) > widest) widest = shown_width(&entries[i]);
    int colw = widest + 2, ncols = width / colw;
    if (ncols < 1) ncols = 1;
    int nrows = (n + ncols - 1) / ncols;
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; c < ncols; c++) {
            int i = c * nrows + r;
            if (i >= n) break;
            print_name(&entries[i]);
            if ((c + 1) * nrows + r < n)
                for (int pad = shown_width(&entries[i]); pad < colw; pad++) putchar(' ');
        }
        putchar('\n');
    }
}

static void list_dir(const char* path) {
    DIR* d = opendir(path);
    if (!d) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        status = 1;
        return;
    }
    entry_t* entries = 0;
    int n = 0, cap = 0;
    struct dirent* de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' && !show_all) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            entries = (entry_t*)realloc(entries, (size_t)cap * sizeof(entry_t));
            if (!entries) break;
        }
        entries[n].name = strdup(de->d_name);
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        entries[n].have_st = stat(full, &entries[n].st) == 0;
        n++;
    }
    closedir(d);
    if (entries) list(entries, n);
    for (int i = 0; i < n; i++) free(entries[i].name);
    free(entries);
}

int main(int argc, char** argv) {
    int first = 1;
    for (; first < argc && argv[first][0] == '-' && argv[first][1]; first++) {
        for (const char* o = argv[first] + 1; *o; o++) {
            if (*o == 'a') show_all = 1;
            else if (*o == 'l') long_format = 1;
            else if (*o == '1') one_per_line = 1;
            else {
                fprintf(stderr, "usage: ls [-a] [-l] [-1] [PATH...]\n");
                return 2;
            }
        }
    }
    tty = isatty(1);
    struct winsize ws;
    if (tty && ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) width = ws.ws_col;
    if (first == argc) {
        list_dir(".");
        return status;
    }
    /* Files first, then each directory under its name. */
    entry_t files[64];
    int nfiles = 0, ndirs = 0;
    for (int i = first; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) != 0) {
            fprintf(stderr, "ls: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        } else if (S_ISDIR(st.st_mode)) {
            ndirs++;
        } else if (nfiles < 64) {
            files[nfiles].name = argv[i];
            files[nfiles].st = st;
            files[nfiles++].have_st = 1;
        }
    }
    if (nfiles) list(files, nfiles);
    int shown = nfiles;
    for (int i = first; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (shown++) putchar('\n');
        if (ndirs + nfiles > 1) printf("%s:\n", argv[i]);
        list_dir(argv[i]);
    }
    return status;
}
