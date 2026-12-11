/* Shared memory objects (see shm.h).
 *
 * Each object owns its page frames. User mappings of them carry PAGE_SHARED,
 * so paging.c neither copies them on fork nor frees them on unmap; instead a
 * table of mapping records (address space, address range, object) tells this
 * module which objects are still mapped. Records are trimmed or split when
 * part of a mapping is unmapped and copied when an address space is cloned.
 *
 * Everything here runs in system calls, which are not preempted, or with
 * interrupts disabled (a task ending), so no locking is needed. All state is
 * allocated with kmalloc: objects outlive the process that made them. */
#include "shm.h"
#include "heap.h"
#include "cykastd.h"
#include "permissions.h"
#include "../../libc/include/cykos/errno.h"

#define SHM_PAGE        4096u
/* The tables start this big and double when full. */
#define SHM_FIRST_OBJECTS 64
#define SHM_FIRST_MAPS    256

typedef struct {
    int in_use;
    int named;                  /* reachable as /dev/shm/name */
    char name[SHM_NAME_MAX];
    int user_pages;             /* frames[] are page numbers of user frames (shm_create_pages) */
    int read_only;              /* never mapped writable again (shm_seal) */
    unsigned int seals;         /* SHM_SEAL_*: memfd seals (fcntl F_ADD_SEALS) */
    unsigned int serial;        /* tells this object from a later one in the same slot */
    unsigned int size;          /* bytes, as set by ftruncate */
    unsigned int page_count;    /* frames allocated: size rounded up to pages */
    unsigned int* frames;
    unsigned int refs;          /* open descriptors */
    unsigned int maps;          /* mapping records */
    unsigned int mode, uid, gid;
} shm_object_t;

typedef struct {
    paging_space_t* space;      /* 0: free record */
    unsigned int start, end;    /* user address range */
    unsigned int first_page;    /* object page mapped at `start` */
    int id;
    int may_write;              /* mapped writable, or made writable by mprotect */
} shm_map_t;

/* Both tables grow (kernel heap, doubled) and never shrink. Pointers into
 * them are not kept across a call that may grow them. */
static shm_object_t* g_objects;
static int g_object_count;
static shm_map_t* g_maps;
static int g_map_count;
static unsigned int g_next_serial = 1;

/* Doubles a table of `*count` entries of `size` bytes; 0 when out of memory. */
static int shm_grow(void** table, int* count, int first, unsigned int size) {
    int wanted = *count ? *count * 2 : first;
    unsigned char* bigger = (unsigned char*)kcalloc((unsigned int)wanted, size);
    if (!bigger) return 0;
    if (*table) {
        memcpy(bigger, *table, (unsigned int)*count * size);
        free(*table);
    }
    *table = bigger;
    *count = wanted;
    return 1;
}

static int shm_ready(void) {
    if (g_objects) return 1;
    if (!shm_grow((void**)&g_maps, &g_map_count, SHM_FIRST_MAPS, sizeof(shm_map_t))) return 0;
    return shm_grow((void**)&g_objects, &g_object_count, SHM_FIRST_OBJECTS, sizeof(shm_object_t));
}

static shm_object_t* shm_get(int id) {
    if (!g_objects || id < 0 || id >= g_object_count || !g_objects[id].in_use) return (void*)0;
    return &g_objects[id];
}

/* Frees the object once nothing can reach it any more. */
static void shm_release_if_unused(int id) {
    shm_object_t* o = shm_get(id);
    if (!o || o->named || o->refs || o->maps) return;
    for (unsigned int i = 0; i < o->page_count; i++) {
        if (o->user_pages) paging_free_pfn(o->frames[i]);
        else paging_free_frame(o->frames[i]);
    }
    free(o->frames);
    memset(o, 0, sizeof(*o));
}

static int shm_name_equal(const char* a, const char* b) {
    for (;; a++, b++) {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a;
        char y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static int shm_check_name(const char* name) {
    unsigned int n = 0;
    if (!name || !name[0]) return -EINVAL;
    for (; name[n]; n++) {
        if (name[n] == '/') return -EINVAL;
        if (n + 1u >= SHM_NAME_MAX) return -ENAMETOOLONG;
    }
    if ((n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.')) return -EINVAL;
    return 0;
}

static int shm_find_name(const char* name) {
    if (!g_objects) return -1;
    for (int i = 0; i < g_object_count; i++) {
        if (g_objects[i].in_use && g_objects[i].named && shm_name_equal(g_objects[i].name, name))
            return i;
    }
    return -1;
}

static int shm_new_object(void) {
    int i = 0;
    while (i < g_object_count && g_objects[i].in_use) i++;
    if (i == g_object_count && !shm_grow((void**)&g_objects, &g_object_count, SHM_FIRST_OBJECTS,
                                         sizeof(shm_object_t)))
        return -ENFILE;
    memset(&g_objects[i], 0, sizeof(g_objects[i]));
    g_objects[i].in_use = 1;
    g_objects[i].serial = g_next_serial++;
    g_objects[i].uid = permissions_uid();
    g_objects[i].gid = permissions_gid();
    g_objects[i].seals = SHM_SEAL_SEAL;   /* only memfd_create(MFD_ALLOW_SEALING) may add seals */
    return i;
}

/* Same rule as files: root may do anything, others get the owner, group or
 * other bits of the mode. */
static int shm_allowed(const shm_object_t* o, unsigned int access) {
    unsigned int uid = permissions_uid();
    if (uid == 0) return 1;
    unsigned int bits = uid == o->uid ? o->mode >> 6 : permissions_gid() == o->gid ? o->mode >> 3 : o->mode;
    return (bits & access & 7u) == (access & 7u);
}

/* Highest object page (exclusive) any mapping record uses. */
static unsigned int shm_mapped_pages(int id) {
    unsigned int high = 0;
    for (int i = 0; i < g_map_count; i++) {
        shm_map_t* m = &g_maps[i];
        if (!m->space || m->id != id) continue;
        unsigned int last = m->first_page + (m->end - m->start) / SHM_PAGE;
        if (last > high) high = last;
    }
    return high;
}

int shm_truncate(int id, unsigned int size) {
    shm_object_t* o = shm_get(id);
    if (!o) return -EBADF;
    if (o->user_pages || o->read_only) return -EPERM;
    if (size > SHM_SIZE_MAX) return -EFBIG;
    if ((size < o->size && (o->seals & SHM_SEAL_SHRINK)) || (size > o->size && (o->seals & SHM_SEAL_GROW)))
        return -EPERM;
    unsigned int pages = (size + SHM_PAGE - 1u) / SHM_PAGE;
    if (pages < o->page_count && o->maps && shm_mapped_pages(id) > pages) return -EBUSY;
    if (pages > o->page_count) {
        unsigned int* frames = (unsigned int*)kmalloc(pages * sizeof(unsigned int));
        if (!frames) return -ENOMEM;
        if (o->page_count) memcpy(frames, o->frames, o->page_count * sizeof(unsigned int));
        for (unsigned int i = o->page_count; i < pages; i++) {
            frames[i] = paging_alloc_frame();
            if (!frames[i]) {
                while (i-- > o->page_count) paging_free_frame(frames[i]);
                free(frames);
                return -ENOMEM;
            }
        }
        free(o->frames);
        o->frames = frames;
    } else {
        for (unsigned int i = pages; i < o->page_count; i++) paging_free_frame(o->frames[i]);
        if (!pages) {
            free(o->frames);
            o->frames = (void*)0;
        }
    }
    o->page_count = pages;
    /* Bytes past the new end read as zero if the object grows again. */
    if (size < o->size && (size % SHM_PAGE)) {
        unsigned char* last = (unsigned char*)paging_frame_pointer(o->frames[size / SHM_PAGE]);
        memset(last + size % SHM_PAGE, 0, SHM_PAGE - size % SHM_PAGE);
    }
    o->size = size;
    return 0;
}

int shm_open_name(const char* name, int flags, unsigned int access, unsigned int mode, int* id_out) {
    int r = shm_check_name(name);
    if (r) return r;
    if (!shm_ready()) return -ENOMEM;
    int id = shm_find_name(name);
    if (id >= 0) {
        if ((flags & SHM_OPEN_CREATE) && (flags & SHM_OPEN_EXCLUSIVE)) return -EEXIST;
        if (!shm_allowed(&g_objects[id], access)) return -EACCES;
        if (flags & SHM_OPEN_TRUNCATE) {
            r = shm_truncate(id, 0);
            if (r) return r;
        }
    } else {
        if (!(flags & SHM_OPEN_CREATE)) return -ENOENT;
        id = shm_new_object();
        if (id < 0) return id;
        shm_object_t* o = &g_objects[id];
        o->named = 1;
        o->mode = mode & 0777u & ~permissions_umask();
        memcpy(o->name, name, strlen(name) + 1u);
    }
    g_objects[id].refs++;
    *id_out = id;
    return 0;
}

int shm_unlink_name(const char* name) {
    int r = shm_check_name(name);
    if (r) return r;
    int id = shm_find_name(name);
    if (id < 0) return -ENOENT;
    if (!shm_allowed(&g_objects[id], CYK_PERMISSION_WRITE)) return -EACCES;
    g_objects[id].named = 0;
    shm_release_if_unused(id);
    return 0;
}

int shm_create_anonymous(unsigned int size, int* id_out) {
    if (!shm_ready()) return -ENOMEM;
    int id = shm_new_object();
    if (id < 0) return id;
    g_objects[id].mode = 0600u;
    g_objects[id].refs = 1;
    int r = shm_truncate(id, size);
    if (r) {
        g_objects[id].refs = 0;
        shm_release_if_unused(id);
        return r;
    }
    *id_out = id;
    return 0;
}

void shm_ref(int id) {
    shm_object_t* o = shm_get(id);
    if (o) o->refs++;
}

void shm_unref(int id) {
    shm_object_t* o = shm_get(id);
    if (!o || !o->refs) return;
    o->refs--;
    shm_release_if_unused(id);
}

/* A nameless object of `pages` user frames, for the kernel only (the file
 * cache): no size limit beyond memory, and frames anywhere in physical
 * memory, so it is reached only through mappings. */
int shm_create_pages(unsigned int pages, int* id_out) {
    if (!pages || !shm_ready()) return -EINVAL;
    unsigned int* frames = (unsigned int*)kmalloc(pages * sizeof(unsigned int));
    if (!frames) return -ENOMEM;
    for (unsigned int i = 0; i < pages; i++) {
        frames[i] = paging_alloc_user_pfn();
        if (!frames[i]) {
            while (i--) paging_free_pfn(frames[i]);
            free(frames);
            return -ENOMEM;
        }
    }
    int id = shm_new_object();
    if (id < 0) {
        for (unsigned int i = 0; i < pages; i++) paging_free_pfn(frames[i]);
        free(frames);
        return id;
    }
    shm_object_t* o = &g_objects[id];
    o->user_pages = 1;
    o->mode = 0400u;
    o->refs = 1;
    o->frames = frames;
    o->page_count = pages;
    o->size = pages * SHM_PAGE;
    *id_out = id;
    return 0;
}

void shm_seal(int id) {
    shm_object_t* o = shm_get(id);
    if (o) o->read_only = 1;
}

int shm_add_seals(int id, unsigned int seals) {
    shm_object_t* o = shm_get(id);
    if (!o) return -EBADF;
    if (seals & ~SHM_SEALS_ALL) return -EINVAL;
    if (o->seals & SHM_SEAL_SEAL) return -EPERM;
    if ((seals & SHM_SEAL_WRITE) && !(o->seals & SHM_SEAL_WRITE)) {
        for (int i = 0; i < g_map_count; i++) {
            if (g_maps[i].space && g_maps[i].id == id && g_maps[i].may_write) return -EBUSY;
        }
    }
    o->seals |= seals;
    return 0;
}

int shm_get_seals(int id) {
    shm_object_t* o = shm_get(id);
    return o ? (int)o->seals : -EBADF;
}

void shm_allow_sealing(int id) {
    shm_object_t* o = shm_get(id);
    if (o) o->seals &= ~SHM_SEAL_SEAL;
}

/* An object that may never be written: shm_seal'd or F_SEAL_WRITE. */
static int shm_unwritable(const shm_object_t* o) {
    return o->read_only || (o->seals & SHM_SEAL_WRITE);
}

unsigned int shm_serial(int id) {
    shm_object_t* o = shm_get(id);
    return o ? o->serial : 0;
}

int shm_range_sealed(paging_space_t* space, unsigned int start, unsigned int end) {
    for (int i = 0; i < g_map_count; i++) {
        shm_map_t* m = &g_maps[i];
        if (m->space != space || m->end <= start || m->start >= end) continue;
        shm_object_t* o = shm_get(m->id);
        if (o && shm_unwritable(o)) return 1;
    }
    return 0;
}

void shm_range_made_writable(paging_space_t* space, unsigned int start, unsigned int end) {
    for (int i = 0; i < g_map_count; i++) {
        shm_map_t* m = &g_maps[i];
        if (m->space == space && m->end > start && m->start < end) m->may_write = 1;
    }
}

unsigned int shm_size(int id) {
    shm_object_t* o = shm_get(id);
    return o ? o->size : 0;
}

void shm_stat(int id, unsigned int* mode, unsigned int* uid, unsigned int* gid) {
    shm_object_t* o = shm_get(id);
    *mode = o ? o->mode : 0;
    *uid = o ? o->uid : 0;
    *gid = o ? o->gid : 0;
}

static int shm_copy(int id, unsigned int offset, unsigned char* buffer, unsigned int length, int to_object) {
    shm_object_t* o = shm_get(id);
    if (!o) return -EBADF;
    if (o->user_pages || (to_object && o->read_only)) return -EPERM;
    if (offset >= o->size) return 0;
    if (length > o->size - offset) length = o->size - offset;
    unsigned int done = 0;
    while (done < length) {
        unsigned int at = offset + done;
        unsigned int chunk = SHM_PAGE - at % SHM_PAGE;
        if (chunk > length - done) chunk = length - done;
        unsigned char* page = (unsigned char*)paging_frame_pointer(o->frames[at / SHM_PAGE]) + at % SHM_PAGE;
        if (to_object) memcpy(page, buffer + done, chunk);
        else memcpy(buffer + done, page, chunk);
        done += chunk;
    }
    return (int)done;
}

int shm_read(int id, unsigned int offset, void* buffer, unsigned int length) {
    return shm_copy(id, offset, (unsigned char*)buffer, length, 0);
}

int shm_write(int id, unsigned int offset, const void* buffer, unsigned int length) {
    shm_object_t* o = shm_get(id);
    if (o && (o->seals & SHM_SEAL_WRITE)) return -EPERM;
    return shm_copy(id, offset, (unsigned char*)buffer, length, 1);
}

/* The index of a free mapping record (the table grows), or -1. */
static int shm_free_record(void) {
    int i = 0;
    while (i < g_map_count && g_maps[i].space) i++;
    if (i == g_map_count && !shm_grow((void**)&g_maps, &g_map_count, SHM_FIRST_MAPS, sizeof(shm_map_t)))
        return -1;
    return i;
}

int shm_map(paging_space_t* space, int id, unsigned int address, unsigned int offset,
            unsigned int length, int writable) {
    shm_object_t* o = shm_get(id);
    if (!o) return -EBADF;
    if (!space || !length || (offset % SHM_PAGE) || (address % SHM_PAGE)) return -EINVAL;
    unsigned int first = offset / SHM_PAGE;
    unsigned int pages = length / SHM_PAGE + (length % SHM_PAGE ? 1u : 0u);
    if (first > o->page_count || pages > o->page_count - first) return -ENXIO;
    if (writable && o->read_only) return -EACCES;
    if (writable && (o->seals & SHM_SEAL_WRITE)) return -EPERM;
    int slot = shm_free_record();
    if (slot < 0) return -ENOMEM;
    o = shm_get(id);   /* the object table did not move, but be plain about it */
    int mapped = o->user_pages ? paging_map_user_pfns(space, address, o->frames + first, pages, writable)
                               : paging_map_user_frames(space, address, o->frames + first, pages, writable);
    if (mapped != 0) return -ENOMEM;
    shm_map_t* record = &g_maps[slot];
    record->space = space;
    record->start = address;
    record->end = address + pages * SHM_PAGE;
    record->first_page = first;
    record->id = id;
    record->may_write = writable;
    o->maps++;
    return 0;
}

static void shm_drop_record(shm_map_t* m) {
    int id = m->id;
    memset(m, 0, sizeof(*m));
    shm_object_t* o = shm_get(id);
    if (o && o->maps) o->maps--;
    shm_release_if_unused(id);
}

void shm_space_unmapped(paging_space_t* space, unsigned int start, unsigned int end) {
    if (!g_maps) return;
    for (int i = 0; i < g_map_count; i++) {
        shm_map_t* m = &g_maps[i];
        if (m->space != space || m->end <= start || m->start >= end) continue;
        if (start <= m->start && end >= m->end) {
            shm_drop_record(m);
        } else if (start <= m->start) {          /* the front went */
            m->first_page += (end - m->start) / SHM_PAGE;
            m->start = end;
        } else if (end >= m->end) {              /* the back went */
            m->end = start;
        } else {                                 /* a hole in the middle */
            int t = shm_free_record();           /* may move the table */
            if (t < 0) continue;   /* keep the whole record: the object just lives longer */
            m = &g_maps[i];
            shm_map_t* tail = &g_maps[t];
            *tail = *m;
            tail->first_page += (end - m->start) / SHM_PAGE;
            tail->start = end;
            m->end = start;
            g_objects[m->id].maps++;
        }
    }
}

void shm_space_destroyed(paging_space_t* space) {
    if (!g_maps) return;
    for (int i = 0; i < g_map_count; i++) {
        if (g_maps[i].space == space) shm_drop_record(&g_maps[i]);
    }
}

int shm_space_cloned(paging_space_t* src, paging_space_t* dst) {
    if (!g_maps) return 0;
    int count = g_map_count;   /* records added below are dst's */
    for (int i = 0; i < count; i++) {
        if (g_maps[i].space != src) continue;
        int c = shm_free_record();
        if (c < 0) return -ENOMEM;   /* the caller destroys dst, dropping its copies */
        g_maps[c] = g_maps[i];
        g_maps[c].space = dst;
        g_objects[g_maps[c].id].maps++;
    }
    return 0;
}
