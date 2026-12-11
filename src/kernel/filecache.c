/* The file cache (see filecache.h).
 *
 * Entries are kept in a table that grows (kernel heap) and name a file by
 * its filesystem, volume and first cluster (the inode number on ext2) plus
 * its size, and a range of it by page offset and page count. An entry holds
 * no reference to its object: the object lives while it is mapped, and an
 * entry whose object is gone (its serial number no longer matches) is
 * dropped when found. */
#include "filecache.h"
#include "shm.h"
#include "heap.h"
#include "cykastd.h"
#include "../../libc/include/cykos/errno.h"

#define FILECACHE_PAGE 4096u
#define FILECACHE_FIRST 16

typedef struct {
    int used;
    const vfs_driver_t* driver;
    unsigned char volume;
    unsigned int cluster;
    unsigned int file_size;
    unsigned int offset;        /* bytes, page-aligned */
    unsigned int pages;
    int id;                     /* the shm object */
    unsigned int serial;        /* shm_serial(id) when it was made */
} filecache_entry_t;

static filecache_entry_t* g_entries;
static unsigned int g_entry_count;

static int same_file(const filecache_entry_t* e, const vfs_file_t* file) {
    return e->driver == file->driver && e->volume == file->volume_index && e->cluster == file->first_cluster;
}

/* The entry for exactly this range, or -1; drops entries whose object went. */
static int filecache_find(const vfs_file_t* file, unsigned int offset, unsigned int pages) {
    for (unsigned int i = 0; i < g_entry_count; i++) {
        filecache_entry_t* e = &g_entries[i];
        if (!e->used) continue;
        if (shm_serial(e->id) != e->serial) {
            e->used = 0;
            continue;
        }
        if (same_file(e, file) && e->file_size == file->size && e->offset == offset && e->pages == pages)
            return (int)i;
    }
    return -1;
}

static filecache_entry_t* filecache_new_entry(void) {
    for (unsigned int i = 0; i < g_entry_count; i++)
        if (!g_entries[i].used) return &g_entries[i];
    unsigned int wanted = g_entry_count ? g_entry_count * 2u : FILECACHE_FIRST;
    filecache_entry_t* bigger = (filecache_entry_t*)kcalloc(wanted, sizeof(filecache_entry_t));
    if (!bigger) return (filecache_entry_t*)0;
    if (g_entries) {
        memcpy(bigger, g_entries, g_entry_count * sizeof(filecache_entry_t));
        free(g_entries);
    }
    g_entries = bigger;
    filecache_entry_t* e = &g_entries[g_entry_count];
    g_entry_count = wanted;
    return e;
}

int filecache_map(paging_space_t* space, const vfs_file_t* file, unsigned int offset,
                  unsigned int address, unsigned int length, int executable) {
    if (!space || !file || !file->driver || !length || (offset % FILECACHE_PAGE) ||
        (address % FILECACHE_PAGE) || (length % FILECACHE_PAGE) || offset >= file->size)
        return -EINVAL;
    unsigned int pages = length / FILECACHE_PAGE;
    int found = filecache_find(file, offset, pages);
    if (found >= 0) {
        int r = shm_map(space, g_entries[found].id, address, 0, length, 0);
        if (r == 0 && !executable) (void)paging_protect_user_range(space, address, length, 1, 0, 0);
        return r;
    }

    /* First use: read the range into a new object through a writable
     * mapping here, then seal it and take write access away. */
    int id;
    int r = shm_create_pages(pages, &id);
    if (r) return r;
    r = shm_map(space, id, address, 0, length, 1);
    if (r == 0) {
        unsigned int bytes = file->size - offset < length ? file->size - offset : length;
        if (vfs_read_at(file, offset, (void*)address, bytes) != (int)bytes) r = -EIO;
    }
    if (r == 0) {
        shm_seal(id);
        r = paging_protect_user_range(space, address, length, 1, 0, executable) == 0 ? 0 : -ENOMEM;
    }
    if (r == 0) {
        filecache_entry_t* e = filecache_new_entry();
        if (e) {   /* without an entry the pages are just not shared */
            e->used = 1;
            e->driver = file->driver;
            e->volume = file->volume_index;
            e->cluster = file->first_cluster;
            e->file_size = file->size;
            e->offset = offset;
            e->pages = pages;
            e->id = id;
            e->serial = shm_serial(id);
        }
    } else {
        (void)paging_free_user_range(space, address, length);   /* drops the mapping, if any */
    }
    shm_unref(id);   /* the mapping keeps the object */
    return r;
}

void filecache_forget(const vfs_file_t* file) {
    if (!file) return;
    for (unsigned int i = 0; i < g_entry_count; i++)
        if (g_entries[i].used && same_file(&g_entries[i], file)) g_entries[i].used = 0;
}
