#include "permissions.h"
#include "vfs.h"
#include "cykastd.h"
#include "heap.h"

/* Records exist only for files whose mode or owner differs from the default
 * (see default_mode); the table starts small and grows on demand. */
#define PERMISSION_ENTRIES_INITIAL 128u
#define PERMISSION_ENTRIES_MAX 2048u
#define PERMISSION_DB "/ETC/PERMISSIONS.DB"
#define PERMISSION_PATH_MAX VFS_PATH_MAX

/* The database: a header, then per record mode, uid, gid, the path length
 * and the path bytes (no terminator). Version 1 stored each path in a fixed
 * 128-byte field; such a file is still read, and rewritten as version 2 on
 * the next change. */
#define PERMISSION_MAGIC_V1 0x43595031u
#define PERMISSION_MAGIC 0x43595032u
#define PERMISSION_V1_PATH 128u

typedef struct {
    unsigned int magic;
    unsigned int count;
} permission_header_t;

typedef struct {
    char path[PERMISSION_V1_PATH];
    unsigned int mode;
    unsigned int uid;
    unsigned int gid;
} permission_record_v1_t;

typedef struct {
    unsigned int mode;
    unsigned int uid;
    unsigned int gid;
    unsigned int path_length;
} permission_record_t;

/* `path` is a kmalloc'd canonical path owned by the record. delete_entry
 * keeps it, so a failed save can put the record back; callers free it with
 * drop_path once the change is saved. */
typedef struct {
    char* path;
    unsigned int mode;
    unsigned int uid;
    unsigned int gid;
} permission_entry_t;

static permission_entry_t* g_entries;
static unsigned int g_count;
static unsigned int g_capacity;
static unsigned int g_uid;
static unsigned int g_gid;
static unsigned int g_umask = 0022;
static int g_ready;
static int g_persisting;
static int g_metadata_degraded;

static char permission_upper(char c) {
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static char* copy_path(const char* path) {
    unsigned int length = (unsigned int)strlen(path) + 1u;
    char* copy = (char*)kmalloc(length);
    if (copy) memcpy(copy, path, length);
    return copy;
}

static void drop_path(char* path) {
    if (path) free(path);
}

static int path_equal(const char* a, const char* b) {
    while (*a && *b) {
        if (permission_upper(*a) != permission_upper(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

int permissions_normalize_path(const char* path, char output[PERMISSION_PATH_MAX]) {
    if (!path || !output || !path[0]) return -1;

    char joined[2u * PERMISSION_PATH_MAX];
    unsigned int length = 0;
    if (path[0] != '/' && path[0] != '\\') {
        char cwd[PERMISSION_PATH_MAX];
        int cwd_length = vfs_getcwd(cwd, sizeof(cwd));
        if (cwd_length < 1 || cwd_length >= (int)sizeof(cwd)) return -1;
        if ((unsigned int)cwd_length + 1u >= sizeof(joined)) return -1;
        memcpy(joined, cwd, (unsigned int)cwd_length);
        length = (unsigned int)cwd_length;
        if (length > 1 && joined[length - 1] != '/') joined[length++] = '/';
    }

    unsigned int path_index = 0;
    while (path[path_index]) {
        if (length >= sizeof(joined) - 1) return -1;
        char c = path[path_index++];
        joined[length++] = c == '\\' ? '/' : c;
    }
    joined[length] = '\0';
    if (joined[0] != '/') return -1;

    unsigned int output_length = 1;
    output[0] = '/';
    unsigned int pos = 0;
    while (pos < length) {
        while (pos < length && joined[pos] == '/') pos++;
        if (pos >= length) break;
        unsigned int start = pos;
        while (pos < length && joined[pos] != '/') pos++;
        unsigned int component_length = pos - start;
        if (component_length == 1 && joined[start] == '.') continue;
        if (component_length == 2 && joined[start] == '.' && joined[start + 1] == '.') {
            while (output_length > 1 && output[output_length - 1] != '/') output_length--;
            if (output_length > 1) output_length--;
            continue;
        }
        unsigned int separator = output_length > 1 ? 1u : 0u;
        if (output_length + separator + component_length >= PERMISSION_PATH_MAX) return -1;
        if (separator) output[output_length++] = '/';
        for (unsigned int i = 0; i < component_length; i++)
            output[output_length++] = permission_upper(joined[start + i]);
    }
    output[output_length] = '\0';
    return 0;
}

static int find_entry(const char* canonical_path) {
    for (unsigned int i = 0; i < g_count; i++)
        if (path_equal(g_entries[i].path, canonical_path)) return (int)i;
    return -1;
}

static int path_is_executable(const char* path, const vfs_file_t* file) {
    const char* leaf = path;
    for (const char* p = path; *p; p++) if (*p == '/') leaf = p + 1;
    unsigned int length = (unsigned int)strlen(leaf);
    if (length >= 4) {
        const char* suffix = leaf + length - 4;
        if (path_equal(suffix, ".BIN") || path_equal(suffix, ".COM") ||
            path_equal(suffix, ".SHE")) return 1;
    }

    /* Toolchain programs such as gcc, cc1, as, and ld have no extension.
     * FAT does not store Unix mode bits, so recognize native i386 ELF
     * executables from their header when assigning the default mode. */
    if (!file || file->size < 20u) return 0;
    unsigned char header[20];
    if (vfs_read_at(file, 0, header, sizeof(header)) != (int)sizeof(header)) return 0;
    return header[0] == 0x7Fu && header[1] == 'E' && header[2] == 'L' &&
           header[3] == 'F' && header[4] == 1 && header[5] == 1 &&
           header[18] == 3 && header[19] == 0 &&
           header[16] == 2 && header[17] == 0;
}

/* Mode of a file that has no record: what the files in the image get. */
static unsigned int default_mode(const char* canonical_path, const vfs_file_t* file) {
    if (file->attributes & 0x10) return 0040755u;
    return path_is_executable(canonical_path, file) ? 0100755u : 0100644u;
}

/* Makes room for one more record. */
static int reserve_entry(void) {
    if (g_count < g_capacity) return 0;
    if (g_capacity >= PERMISSION_ENTRIES_MAX) return -1;
    unsigned int capacity = g_capacity ? g_capacity * 2u : PERMISSION_ENTRIES_INITIAL;
    if (capacity > PERMISSION_ENTRIES_MAX) capacity = PERMISSION_ENTRIES_MAX;
    /* The table outlives the program that happens to be running. */
    unsigned int owner = heap_get_allocation_owner();
    heap_set_allocation_owner(0);
    permission_entry_t* grown = (permission_entry_t*)realloc(g_entries,
        capacity * sizeof(permission_entry_t));
    heap_set_allocation_owner(owner);
    if (!grown) return -1;
    memset(grown + g_capacity, 0, (capacity - g_capacity) * sizeof(permission_entry_t));
    g_entries = grown;
    g_capacity = capacity;
    return 0;
}

static void delete_entry(unsigned int index) {
    for (unsigned int i = index + 1; i < g_count; i++)
        g_entries[i - 1] = g_entries[i];
    g_count--;
    memset(&g_entries[g_count], 0, sizeof(g_entries[g_count]));
}

static int ensure_entry(const char* canonical_path, int is_dir) {
    (void)is_dir;
    int index = find_entry(canonical_path);
    if (index >= 0) return index;
    if (!canonical_path || strlen(canonical_path) >= PERMISSION_PATH_MAX ||
        reserve_entry() != 0) return -1;

    vfs_file_t file;
    if (vfs_find_file(canonical_path, &file) != 0) return -1;
    char* path = copy_path(canonical_path);
    if (!path) return -1;
    index = (int)g_count++;
    permission_entry_t* entry = &g_entries[index];
    memset(entry, 0, sizeof(*entry));
    entry->path = path;
    entry->mode = default_mode(canonical_path, &file);
    entry->uid = 0;
    entry->gid = 0;
    return index;
}

static int persist(void) {
    if (!g_ready || !g_entries) return 0;
    unsigned int bytes = sizeof(permission_header_t);
    for (unsigned int i = 0; i < g_count; i++)
        bytes += sizeof(permission_record_t) + (unsigned int)strlen(g_entries[i].path);
    unsigned char* data = (unsigned char*)malloc(bytes);
    if (!data) return -1;
    permission_header_t header = { PERMISSION_MAGIC, g_count };
    memcpy(data, &header, sizeof(header));
    unsigned int at = sizeof(header);
    for (unsigned int i = 0; i < g_count; i++) {
        permission_record_t record = { g_entries[i].mode, g_entries[i].uid, g_entries[i].gid,
                                       (unsigned int)strlen(g_entries[i].path) };
        memcpy(data + at, &record, sizeof(record));
        at += sizeof(record);
        memcpy(data + at, g_entries[i].path, record.path_length);
        at += record.path_length;
    }
    g_persisting = 1;
    int result = vfs_write_file(PERMISSION_DB, data, bytes);
    g_persisting = 0;
    free(data);
    return result;
}

/* Adds a record read from the database, if it still names a file. */
static int load_record(const char* path, unsigned int path_length,
                       unsigned int mode, unsigned int uid, unsigned int gid) {
    if (!path_length || path_length >= PERMISSION_PATH_MAX) return 0;
    char stored[PERMISSION_PATH_MAX];
    memcpy(stored, path, path_length);
    stored[path_length] = '\0';
    if (strlen(stored) != path_length) return 0;
    char canonical[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(stored, canonical) != 0 || !path_equal(stored, canonical)) return 0;
    vfs_file_t file;
    if (vfs_find_file(canonical, &file) != 0) return 0;
    if ((mode & 0170000u) != 0100000u && (mode & 0170000u) != 0040000u) return 0;
    if (find_entry(canonical) >= 0) return 0;
    if (reserve_entry() != 0) return -1;
    char* copy = copy_path(canonical);
    if (!copy) return -1;
    permission_entry_t* entry = &g_entries[g_count++];
    entry->path = copy;
    entry->mode = mode;
    entry->uid = uid;
    entry->gid = gid;
    return 0;
}

void permissions_init(void) {
    permission_header_t header;
    unsigned int cap = sizeof(permission_header_t) +
        (sizeof(permission_record_t) + PERMISSION_PATH_MAX) * PERMISSION_ENTRIES_MAX;
    vfs_file_t db;
    if (vfs_find_file(PERMISSION_DB, &db) == 0 && db.size < cap) cap = db.size;
    if (cap < sizeof(permission_header_t)) cap = sizeof(permission_header_t);
    unsigned char* data = (unsigned char*)malloc(cap);
    if (!data) return;
    g_uid = 0;
    g_gid = 0;
    g_umask = 0022;
    g_count = 0;
    g_ready = 0;
    g_persisting = 0;
    g_metadata_degraded = 0;
    if (!g_entries && reserve_entry() != 0) { free(data); return; }
    for (unsigned int i = 0; i < g_capacity; i++) drop_path(g_entries[i].path);
    memset(g_entries, 0, g_capacity * sizeof(permission_entry_t));
    (void)vfs_mkdir("/ETC");

    int bytes = vfs_read_file_by_name(PERMISSION_DB, data, cap);
    if (bytes >= (int)sizeof(header)) {
        memcpy(&header, data, sizeof(header));
        unsigned int at = sizeof(header);
        if (header.magic == PERMISSION_MAGIC_V1 && header.count <= PERMISSION_ENTRIES_MAX &&
            (unsigned int)bytes >= at + header.count * sizeof(permission_record_v1_t)) {
            for (unsigned int i = 0; i < header.count; i++, at += sizeof(permission_record_v1_t)) {
                permission_record_v1_t stored;
                memcpy(&stored, data + at, sizeof(stored));
                unsigned int path_length = 0;
                while (path_length < PERMISSION_V1_PATH && stored.path[path_length]) path_length++;
                if (path_length == PERMISSION_V1_PATH) continue;
                if (load_record(stored.path, path_length, stored.mode, stored.uid, stored.gid) != 0) break;
            }
        } else if (header.magic == PERMISSION_MAGIC && header.count <= PERMISSION_ENTRIES_MAX) {
            for (unsigned int i = 0; i < header.count; i++) {
                permission_record_t stored;
                if ((unsigned int)bytes - at < sizeof(stored)) break;
                memcpy(&stored, data + at, sizeof(stored));
                at += sizeof(stored);
                if (stored.path_length > (unsigned int)bytes - at) break;
                const char* path = (const char*)(data + at);
                at += stored.path_length;
                if (load_record(path, stored.path_length, stored.mode, stored.uid, stored.gid) != 0) break;
            }
        }
    }
    free(data);
    g_ready = 1;
}

int permissions_is_ready(void) { return g_ready; }
int permissions_is_persisting(void) { return g_persisting; }
unsigned int permissions_uid(void) { return g_uid; }
unsigned int permissions_gid(void) { return g_gid; }
unsigned int permissions_umask(void) { return g_umask; }
unsigned int permissions_set_umask(unsigned int mask) {
    unsigned int previous = g_umask;
    g_umask = mask & 0777u;
    return previous;
}

void permissions_set_identity(unsigned int uid, unsigned int gid) {
    g_uid = uid;
    g_gid = gid;
}

int permissions_set_uid(unsigned int uid) {
    if (g_uid != 0 && uid != g_uid) return -1;
    g_uid = uid;
    return 0;
}

int permissions_set_gid(unsigned int gid) {
    if (g_uid != 0 && gid != g_gid) return -1;
    g_gid = gid;
    return 0;
}

int permissions_get(const char* path, unsigned int* mode, unsigned int* uid, unsigned int* gid) {
    char canonical[PERMISSION_PATH_MAX];
    vfs_file_t file;
    if (permissions_normalize_path(path, canonical) != 0 || vfs_find_file(canonical, &file) != 0) return -1;
    int index = find_entry(canonical);
    if (index >= 0) {
        if (mode) *mode = g_entries[index].mode;
        if (uid) *uid = g_entries[index].uid;
        if (gid) *gid = g_entries[index].gid;
        return 0;
    }
    int is_dir = (file.attributes & 0x10u) != 0;
    if (mode) *mode = is_dir ? 0040755u : (path_is_executable(canonical, &file) ? 0100755u : 0100644u);
    if (uid) *uid = 0;
    if (gid) *gid = 0;
    return 0;
}

static int mode_allows(unsigned int mode, unsigned int owner, unsigned int group,
                       unsigned int requested) {
    if (g_uid == 0) return !(requested & CYK_PERMISSION_EXEC) || (mode & 0111u);
    unsigned int shift = g_uid == owner ? 6u : (g_gid == group ? 3u : 0u);
    return (((mode >> shift) & requested) == requested);
}

int permissions_check(const char* path, unsigned int requested) {
    if (requested & ~(CYK_PERMISSION_READ | CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC)) return -1;
    if (!g_ready) return 0;
    if (g_metadata_degraded && g_uid != 0) return -1;
    char canonical[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(path, canonical) != 0) return -1;

    /* Every parent directory must grant search permission. */
    if (g_uid != 0) {
        for (unsigned int i = 1; canonical[i]; i++) {
            if (canonical[i] != '/') continue;
            char ancestor[PERMISSION_PATH_MAX];
            memcpy(ancestor, canonical, i);
            ancestor[i] = '\0';
            unsigned int mode, owner, group;
            if (permissions_get(ancestor, &mode, &owner, &group) != 0 ||
                !mode_allows(mode, owner, group, CYK_PERMISSION_EXEC)) return -1;
        }
    }
    unsigned int mode, owner, group;
    if (permissions_get(canonical, &mode, &owner, &group) != 0) return -1;
    return mode_allows(mode, owner, group, requested) ? 0 : -1;
}

int permissions_check_parent(const char* path, unsigned int requested) {
    char canonical[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(path, canonical) != 0) return -1;
    unsigned int length = (unsigned int)strlen(canonical);
    while (length > 0 && canonical[length - 1] != '/') length--;
    if (length == 0) return -1;
    if (length == 1) canonical[1] = '\0';
    else canonical[length - 1] = '\0';
    return permissions_check(canonical, requested);
}

int permissions_chmod(const char* path, unsigned int mode) {
    char canonical[PERMISSION_PATH_MAX];
    unsigned int old_mode, uid, gid;
    if (permissions_normalize_path(path, canonical) != 0 ||
        permissions_check(canonical, 0) != 0 ||
        permissions_get(canonical, &old_mode, &uid, &gid) != 0) return -1;
    if (g_uid != 0 && uid != g_uid) return -1;
    int index = ensure_entry(canonical, 0);
    if (index < 0) return -1;
    unsigned int previous = g_entries[index].mode;
    g_entries[index].mode = (previous & 0170000u) | (mode & 07777u);
    if (persist() != 0) {
        g_entries[index].mode = previous;
        g_metadata_degraded = 1;
        return -1;
    }
    return 0;
}

int permissions_chown(const char* path, unsigned int uid, unsigned int gid) {
    char canonical[PERMISSION_PATH_MAX];
    if (g_uid != 0 || permissions_normalize_path(path, canonical) != 0 ||
        permissions_check(canonical, 0) != 0 || permissions_get(canonical, 0, 0, 0) != 0) return -1;
    int index = ensure_entry(canonical, 0);
    if (index < 0) return -1;
    unsigned int old_uid = g_entries[index].uid;
    unsigned int old_gid = g_entries[index].gid;
    g_entries[index].uid = uid;
    g_entries[index].gid = gid;
    if (persist() != 0) {
        g_entries[index].uid = old_uid;
        g_entries[index].gid = old_gid;
        g_metadata_degraded = 1;
        return -1;
    }
    return 0;
}

int permissions_create(const char* path, unsigned int mode, int is_dir) {
    char canonical[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(path, canonical) != 0) return -1;
    if (path_equal(canonical, PERMISSION_DB)) return 0;
    int index = find_entry(canonical);

    /* A new file whose mode and owner match what it would report without a
     * record (e.g. root creating 0644 files) needs no record at all. */
    unsigned int wanted = (is_dir ? 0040000u : 0100000u) | ((mode & 0777u) & ~g_umask);
    vfs_file_t file;
    if (g_uid == 0 && g_gid == 0 && vfs_find_file(canonical, &file) == 0 &&
        wanted == default_mode(canonical, &file)) {
        if (index < 0) return 0;
        permission_entry_t removed = g_entries[index];
        delete_entry((unsigned int)index);
        if (persist() != 0) {
            for (unsigned int i = g_count; i > (unsigned int)index; i--) g_entries[i] = g_entries[i - 1];
            g_entries[index] = removed;
            g_count++;
            g_metadata_degraded = 1;
            return -1;
        }
        drop_path(removed.path);
        return 0;
    }

    unsigned int previous_count = g_count;
    permission_entry_t previous;
    if (index < 0) {
        char* copy;
        if (reserve_entry() != 0 || !(copy = copy_path(canonical))) return -1;
        index = (int)g_count++;
        memset(&g_entries[index], 0, sizeof(g_entries[index]));
        g_entries[index].path = copy;
    } else {
        previous = g_entries[index];
    }
    g_entries[index].mode = (is_dir ? 0040000u : 0100000u) |
                            ((mode & 0777u) & ~g_umask);
    g_entries[index].uid = g_uid;
    g_entries[index].gid = g_gid;
    if (persist() != 0) {
        if (previous_count == g_count) g_entries[index] = previous;
        else {
            drop_path(g_entries[index].path);
            memset(&g_entries[index], 0, sizeof(g_entries[index]));
            g_count = previous_count;
        }
        g_metadata_degraded = 1;
        return -1;
    }
    return 0;
}

int permissions_remove(const char* path) {
    char canonical[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(path, canonical) != 0) return -1;
    if (path_equal(canonical, PERMISSION_DB)) return 0;
    int index = find_entry(canonical);
    if (index < 0) return 0;
    permission_entry_t removed = g_entries[index];
    delete_entry((unsigned int)index);
    if (persist() != 0) {
        for (unsigned int i = g_count; i > (unsigned int)index; i--)
            g_entries[i] = g_entries[i - 1];
        g_entries[index] = removed;
        g_count++;
        g_metadata_degraded = 1;
        return -1;
    }
    drop_path(removed.path);
    return 0;
}

/* Re-keys the records of a renamed file, or of a directory and everything
 * below it. old_mode/uid/gid are what the old path reported before the move:
 * a file without a record whose default mode changes with its name (for
 * example to or from a .BIN name) gets a record that keeps it. */
int permissions_rename(const char* old_path, const char* new_path,
                       unsigned int old_mode, unsigned int old_uid, unsigned int old_gid) {
    char from[PERMISSION_PATH_MAX], to[PERMISSION_PATH_MAX];
    if (permissions_normalize_path(old_path, from) != 0 ||
        permissions_normalize_path(new_path, to) != 0) return -1;
    if (path_equal(from, to)) return 0;
    unsigned int from_len = (unsigned int)strlen(from), to_len = (unsigned int)strlen(to);

    /* The replaced target's record goes away. */
    int target = find_entry(to);
    if (target >= 0) {
        char* replaced = g_entries[target].path;
        delete_entry((unsigned int)target);
        drop_path(replaced);
    }

    int moved_own = 0;
    for (unsigned int i = 0; i < g_count; i++) {
        char* p = g_entries[i].path;
        unsigned int len = (unsigned int)strlen(p);
        int exact = path_equal(p, from);
        int child = !exact && len > from_len && p[from_len] == '/' &&
                    !strncmp(p, from, from_len);   /* canonical paths are upper case */
        if (!exact && !child) continue;
        char* renamed = (char*)0;
        if (to_len + (len - from_len) < PERMISSION_PATH_MAX &&
            (renamed = (char*)kmalloc(to_len + (len - from_len) + 1u)) != (char*)0) {
            memcpy(renamed, to, to_len);
            memcpy(renamed + to_len, p + from_len, len - from_len + 1);
        }
        drop_path(p);
        if (!renamed) {
            delete_entry(i--);   /* too long to keep: falls back to defaults */
            continue;
        }
        g_entries[i].path = renamed;
        if (exact) moved_own = 1;
    }

    if (!moved_own) {
        vfs_file_t file;
        char* copy;
        if (vfs_find_file(to, &file) == 0 && default_mode(to, &file) != old_mode &&
            reserve_entry() == 0 && (copy = copy_path(to)) != (char*)0) {
            permission_entry_t* entry = &g_entries[g_count++];
            memset(entry, 0, sizeof(*entry));
            entry->path = copy;
            entry->mode = old_mode;
            entry->uid = old_uid;
            entry->gid = old_gid;
        }
    }
    if (persist() != 0) {
        g_metadata_degraded = 1;
        return -1;
    }
    return 0;
}
