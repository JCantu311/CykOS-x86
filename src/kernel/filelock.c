/* Advisory file locks (POSIX record locks and flock); see filelock.h.
 *
 * The locks of all processes are kept in one array of records, grown with
 * kmalloc as needed (no fixed limit). Each record is one owner's lock on
 * one byte range of one file; an owner's records never overlap each other.
 * Callers run with interrupts disabled (system calls), so the table needs
 * no lock of its own. */
#include "filelock.h"
#include "heap.h"
#include "cykastd.h"
#include "../../libc/include/cykos/errno.h"

typedef struct {
    char* path;          /* kmalloc'd absolute path */
    filelock_range_t range;
} filelock_t;

static filelock_t* g_locks;
static unsigned int g_lock_count;
static unsigned int g_lock_capacity;

/* The root filesystem's names do not depend on case. */
static int path_equal(const char* a, const char* b) {
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int overlaps(const filelock_range_t* a, const filelock_range_t* b) {
    return a->start <= b->end && b->start <= a->end;
}

static int same_owner(const filelock_range_t* a, const filelock_range_t* b) {
    return a->pid == b->pid && a->kind == b->kind;
}

static int conflicts(const filelock_range_t* held, const filelock_range_t* want) {
    return held->kind == want->kind && held->pid != want->pid && overlaps(held, want) &&
           (held->type == FILELOCK_WRITE || want->type == FILELOCK_WRITE);
}

static int reserve(unsigned int count) {
    if (count <= g_lock_capacity) return 0;
    unsigned int capacity = g_lock_capacity ? g_lock_capacity * 2u : 16u;
    while (capacity < count) capacity *= 2u;
    filelock_t* grown = (filelock_t*)kmalloc(capacity * sizeof(filelock_t));
    if (!grown) return -ENOMEM;
    if (g_lock_count) memcpy(grown, g_locks, g_lock_count * sizeof(filelock_t));
    if (g_locks) free(g_locks);
    g_locks = grown;
    g_lock_capacity = capacity;
    return 0;
}

static char* copy_path(const char* path) {
    unsigned int length = strlen(path) + 1u;
    char* copy = (char*)kmalloc(length);
    if (copy) memcpy(copy, path, length);
    return copy;
}

static void remove_at(unsigned int i) {
    free(g_locks[i].path);
    g_locks[i] = g_locks[--g_lock_count];
}

int filelock_test(const char* path, const filelock_range_t* want, filelock_range_t* found) {
    for (unsigned int i = 0; i < g_lock_count; i++) {
        if (conflicts(&g_locks[i].range, want) && path_equal(g_locks[i].path, path)) {
            if (found) *found = g_locks[i].range;
            return 1;
        }
    }
    return 0;
}

int filelock_set(const char* path, const filelock_range_t* want) {
    if (want->type != FILELOCK_UNLOCK && filelock_test(path, want, 0)) return -EAGAIN;

    /* Room for the worst case first, so a failure changes nothing: cutting
     * the new range out of one of the process's own locks can leave two
     * pieces, and a new lock adds one record. */
    int r = reserve(g_lock_count + 2u);
    if (r) return r;
    char* key = 0;
    if (want->type != FILELOCK_UNLOCK && !(key = copy_path(path))) return -ENOMEM;

    /* Cut the range out of the process's own locks on the file. */
    unsigned int count = g_lock_count;
    for (unsigned int i = 0; i < count;) {
        filelock_t* lock = &g_locks[i];
        if (!same_owner(&lock->range, want) || !overlaps(&lock->range, want) ||
            !path_equal(lock->path, path)) {
            i++;
            continue;
        }
        int keep_left = lock->range.start < want->start;
        int keep_right = lock->range.end > want->end;
        if (keep_left && keep_right) {
            /* The new range is inside this lock: split it in two. */
            char* right_path = copy_path(lock->path);
            if (!right_path) {
                if (key) free(key);
                return -ENOMEM;
            }
            filelock_t right = *lock;
            right.path = right_path;
            right.range.start = want->end + 1u;
            lock->range.end = want->start - 1u;
            g_locks[g_lock_count++] = right;
            i++;
        } else if (keep_left) {
            lock->range.end = want->start - 1u;
            i++;
        } else if (keep_right) {
            lock->range.start = want->end + 1u;
            i++;
        } else {
            remove_at(i);           /* moves the last record here */
            if (count > g_lock_count) count = g_lock_count;
        }
    }

    if (key) {
        g_locks[g_lock_count].path = key;
        g_locks[g_lock_count].range = *want;
        g_lock_count++;
    }
    return 0;
}

void filelock_release(const char* path, unsigned int pid) {
    for (unsigned int i = 0; i < g_lock_count;) {
        if (g_locks[i].range.pid == pid && g_locks[i].range.kind == FILELOCK_POSIX &&
            (!path || path_equal(g_locks[i].path, path)))
            remove_at(i);
        else
            i++;
    }
}

void filelock_release_flock(unsigned int token) {
    for (unsigned int i = 0; i < g_lock_count;) {
        if (g_locks[i].range.pid == token && g_locks[i].range.kind == FILELOCK_FLOCK)
            remove_at(i);
        else
            i++;
    }
}

void filelock_rename(const char* from, const char* to) {
    unsigned int from_len = strlen(from), to_len = strlen(to);
    for (unsigned int i = 0; i < g_lock_count; i++) {
        char* p = g_locks[i].path;
        unsigned int len = strlen(p), k = 0;
        while (k < from_len && k < len) {
            char x = p[k], y = from[k];
            if (x >= 'a' && x <= 'z') x = (char)(x - 32);
            if (y >= 'a' && y <= 'z') y = (char)(y - 32);
            if (x != y) break;
            k++;
        }
        if (k != from_len || (len != from_len && p[from_len] != '/')) continue;
        char* renamed = (char*)kmalloc(to_len + (len - from_len) + 1u);
        if (!renamed) continue;    /* keeps the old name: the lock still works by it */
        memcpy(renamed, to, to_len);
        memcpy(renamed + to_len, p + from_len, len - from_len + 1u);
        free(p);
        g_locks[i].path = renamed;
    }
}
