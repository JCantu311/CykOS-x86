#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <limits.h>

#define MAX_ENV_VARS 64

static char* g_env_storage[MAX_ENV_VARS + 1];
static int g_env_init = 0;
char** environ = g_env_storage;

static void env_ensure_init(void) {
    if (!g_env_init) {
        g_env_init = 1;
        g_env_storage[0] = "PATH=/USR/BIN:/BIN";
        g_env_storage[1] = "HOME=/HOME/USER";
        g_env_storage[2] = "TMPDIR=/TMP";
        g_env_storage[3] = (void*)0;
    }
}

void __cykos_init_env(char** envp) {
    if (!envp || !envp[0]) {
        env_ensure_init();
        return;
    }
    g_env_init = 1;
    int i = 0;
    while (i < MAX_ENV_VARS && envp[i]) {
        g_env_storage[i] = envp[i];
        i++;
    }
    g_env_storage[i] = (void*)0;
}

char* getenv(const char* name) {
    if (!name || !name[0]) return (void*)0;
    env_ensure_init();
    size_t len = strlen(name);
    for (int i = 0; i < MAX_ENV_VARS && g_env_storage[i]; i++) {
        if (strncmp(g_env_storage[i], name, len) == 0 && g_env_storage[i][len] == '=') {
            return g_env_storage[i] + len + 1;
        }
    }
    return (void*)0;
}

int setenv(const char* name, const char* value, int overwrite) {
    if (!name || !name[0] || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    env_ensure_init();
    size_t nlen = strlen(name);
    size_t vlen = value ? strlen(value) : 0;

    int found = -1;
    int count = 0;
    while (count < MAX_ENV_VARS && g_env_storage[count]) {
        if (strncmp(g_env_storage[count], name, nlen) == 0 && g_env_storage[count][nlen] == '=') {
            found = count;
        }
        count++;
    }
    if (found >= 0 && !overwrite) return 0;
    if (found < 0 && count >= MAX_ENV_VARS) {
        errno = ENOMEM;
        return -1;
    }

    char* entry = (char*)malloc(nlen + 1 + vlen + 1);
    if (!entry) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(entry, name, nlen);
    entry[nlen] = '=';
    if (value && vlen) memcpy(entry + nlen + 1, value, vlen);
    entry[nlen + 1 + vlen] = '\0';

    if (found >= 0) {
        g_env_storage[found] = entry;
    } else {
        g_env_storage[count] = entry;
        g_env_storage[count + 1] = (void*)0;
    }
    return 0;
}

int unsetenv(const char* name) {
    if (!name || !name[0] || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    env_ensure_init();
    size_t len = strlen(name);
    for (int i = 0; i < MAX_ENV_VARS && g_env_storage[i]; i++) {
        if (strncmp(g_env_storage[i], name, len) == 0 && g_env_storage[i][len] == '=') {
            for (int j = i; g_env_storage[j]; j++) {
                g_env_storage[j] = g_env_storage[j + 1];
            }
            return 0;
        }
    }
    return 0;
}

int putenv(char* string) {
    if (!string) return -1;
    char* eq = strchr(string, '=');
    if (!eq) return unsetenv(string);
    size_t nlen = (size_t)(eq - string);
    char name[128];
    if (nlen >= sizeof(name)) return -1;
    memcpy(name, string, nlen);
    name[nlen] = '\0';
    return setenv(name, eq + 1, 1);
}

static unsigned int g_rand_state = 1;

void srand(unsigned int seed) {
    g_rand_state = seed ? seed : 1u;
}

int rand(void) {
    g_rand_state = g_rand_state * 1103515245u + 12345u;
    return (int)((g_rand_state >> 16) & 0x7FFFu);
}

long labs(long j) {
    return j < 0 ? -j : j;
}

static unsigned int g_mkstemp_seq = 0;

int mkstemp(char* tmpl) {
    if (!tmpl) { errno = EINVAL; return -1; }
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned int n = g_mkstemp_seq++;
        for (int i = 5; i >= 0; i--) {
            tmpl[len - 6 + (size_t)i] = (char)('0' + (n % 10u));
            n /= 10u;
        }
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) return fd;
    }
    errno = EEXIST;
    return -1;
}

/* mkostemp(): mkstemp() with extra open() flags (O_APPEND, O_CLOEXEC...). */
int mkostemp(char* tmpl, int flags) {
    if (!tmpl) { errno = EINVAL; return -1; }
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    flags &= ~(O_ACCMODE | O_CREAT | O_EXCL);
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned int n = g_mkstemp_seq++;
        for (int i = 5; i >= 0; i--) {
            tmpl[len - 6 + (size_t)i] = (char)('0' + (n % 10u));
            n /= 10u;
        }
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL | flags, 0600);
        if (fd >= 0) return fd;
    }
    errno = EEXIST;
    return -1;
}

/* mkdtemp(): a new directory, mode 0700, named from tmpl's XXXXXX. */
char* mkdtemp(char* tmpl) {
    if (!tmpl) { errno = EINVAL; return NULL; }
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return NULL;
    }
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned int n = g_mkstemp_seq++;
        for (int i = 5; i >= 0; i--) {
            tmpl[len - 6 + (size_t)i] = (char)('0' + (n % 10u));
            n /= 10u;
        }
        if (mkdir(tmpl, 0700) == 0) return tmpl;
        if (errno != EEXIST) return NULL;
    }
    errno = EEXIST;
    return NULL;
}

char* mktemp(char* tmpl) {
    if (!tmpl) return (void*)0;
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        if (len > 0) tmpl[0] = '\0';
        return tmpl;
    }
    unsigned int n = g_mkstemp_seq++;
    for (int i = 5; i >= 0; i--) {
        tmpl[len - 6 + (size_t)i] = (char)('0' + (n % 10u));
        n /= 10u;
    }
    return tmpl;
}

/* CykOS has no symbolic links, so resolving "." and ".." by name gives the
 * canonical path. Like POSIX, the result must exist and fit in PATH_MAX. */
char* realpath(const char* path, char* resolved_path) {
    if (!path) { errno = EINVAL; return (void*)0; }
    if (!path[0]) { errno = ENOENT; return (void*)0; }
    char joined[2 * PATH_MAX];
    size_t length = 0, path_length = strlen(path);
    if (path[0] != '/') {
        if (!getcwd(joined, PATH_MAX)) return (void*)0;
        length = strlen(joined);
        joined[length++] = '/';
    }
    if (length + path_length >= sizeof(joined)) { errno = ENAMETOOLONG; return (void*)0; }
    memcpy(joined + length, path, path_length + 1);
    length += path_length;

    char out[PATH_MAX];
    size_t out_length = 1;
    out[0] = '/';
    for (size_t pos = 0; pos < length;) {
        while (pos < length && joined[pos] == '/') pos++;
        if (pos >= length) break;
        size_t start = pos;
        while (pos < length && joined[pos] != '/') pos++;
        size_t n = pos - start;
        if (n == 1 && joined[start] == '.') continue;
        if (n == 2 && joined[start] == '.' && joined[start + 1] == '.') {
            while (out_length > 1 && out[out_length - 1] != '/') out_length--;
            if (out_length > 1) out_length--;
            continue;
        }
        size_t separator = out_length > 1 ? 1u : 0u;
        if (out_length + separator + n >= sizeof(out)) { errno = ENAMETOOLONG; return (void*)0; }
        if (separator) out[out_length++] = '/';
        memcpy(out + out_length, joined + start, n);
        out_length += n;
    }
    out[out_length] = '\0';

    struct stat st;
    if (stat(out, &st) != 0) return (void*)0;   /* errno from stat */
    char* result = resolved_path ? resolved_path : (char*)malloc(out_length + 1);
    if (!result) { errno = ENOMEM; return (void*)0; }
    memcpy(result, out, out_length + 1);
    return result;
}
