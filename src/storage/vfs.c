#include "vfs.h"
#include "permissions.h"
#include "cykastd.h"
#include "idt.h"

#define VFS_MAX_DRIVERS 8

extern const vfs_driver_t fat16_vfs_driver;
extern const vfs_driver_t fat32_vfs_driver;
extern const vfs_driver_t ext2_vfs_driver;

static const vfs_driver_t* g_drivers[VFS_MAX_DRIVERS];
static unsigned int g_driver_count;
static const vfs_driver_t* g_root_driver;
static void (*g_change_hook)(const vfs_file_t* file);

void vfs_set_change_hook(void (*hook)(const vfs_file_t* file)) {
    g_change_hook = hook;
}

/* Tells the hook (the kernel's file cache) that a file is about to change. */
static void vfs_changing(const vfs_file_t* file) {
    if (g_change_hook && file) g_change_hook(file);
}

static void vfs_changing_path(const char* path) {
    vfs_file_t file;
    if (g_change_hook && vfs_find_file(path, &file) == 0) g_change_hook(&file);
}

int vfs_register_driver(const vfs_driver_t* driver) {
    if (!driver || !driver->name || !driver->mount_root || g_driver_count >= VFS_MAX_DRIVERS) return -1;
    for (unsigned int i = 0; i < g_driver_count; i++) {
        if (g_drivers[i] == driver) return 0;
    }
    g_drivers[g_driver_count++] = driver;
    return 0;
}

int vfs_mount_root(void) {
    g_root_driver = 0;
    if (vfs_register_driver(&ext2_vfs_driver) != 0 ||
        vfs_register_driver(&fat16_vfs_driver) != 0 ||
        vfs_register_driver(&fat32_vfs_driver) != 0) return -1;
    for (unsigned int i = 0; i < g_driver_count; i++) {
        if (g_drivers[i]->mount_root() == 0) {
            g_root_driver = g_drivers[i];
            return 0;
        }
    }
    return -1;
}

const char* vfs_current_driver(void) {
    return g_root_driver ? g_root_driver->name : "none";
}

int vfs_find_file(const char* path, vfs_file_t* out_file) {
    if (!g_root_driver || !g_root_driver->find_file || !out_file) return -1;
    int result = g_root_driver->find_file(path, out_file);
    if (result == 0) out_file->driver = g_root_driver;
    return result;
}

int vfs_read_at(const vfs_file_t* file, unsigned int offset, void* buffer, unsigned int length) {
    if (!file || !file->driver || !file->driver->read_at) return -1;
    return file->driver->read_at(file, offset, buffer, length);
}

int vfs_can_write_at(const vfs_file_t* file) {
    return file && file->driver && file->driver->write_at && !(file->attributes & 0x10);
}

/* Write-back: write_at may leave data in the filesystem's cache until a
 * descriptor of the file closes. Data that has been dirty for this long is
 * written back by vfs_writeback_poll even while files stay open, so a crash
 * or a power-off loses at most a few seconds of writes. */
#define VFS_WRITEBACK_MS 5000u
static int g_vfs_dirty;
static unsigned int g_vfs_dirty_since;

int vfs_write_at(const vfs_file_t* file, unsigned int offset, const void* data, unsigned int length) {
    if (!vfs_can_write_at(file)) return -1;
    vfs_changing(file);
    int written = file->driver->write_at(file, offset, data, length);
    if (written > 0 && !g_vfs_dirty) {
        g_vfs_dirty = 1;
        g_vfs_dirty_since = idt_get_millis();
    }
    return written;
}

void vfs_writeback_poll(void) {
    if (g_vfs_dirty && idt_get_millis() - g_vfs_dirty_since >= VFS_WRITEBACK_MS) (void)vfs_sync();
}

int vfs_truncate(const char* path, unsigned int length) {
    vfs_file_t file;
    if (!g_root_driver || vfs_find_file(path, &file) != 0 || (file.attributes & 0x10)) return -1;
    if (file.size == length) return 0;
    vfs_changing(&file);
    if (g_root_driver->truncate) return g_root_driver->truncate(&file, length);
    /* Fallback: rewrite the file with the kept prefix (bounded size). */
    if (length > 1024u * 1024u) return -1;
    unsigned char* data = (unsigned char*)calloc(1, length ? length : 1);
    if (!data) return -1;
    unsigned int copy = file.size < length ? file.size : length;
    int ok = (!copy || vfs_read_at(&file, 0, data, copy) == (int)copy) &&
             g_root_driver->write_file && g_root_driver->write_file(path, data, length) == 0;
    free(data);
    return ok ? 0 : -1;
}

int vfs_statfs(vfs_space_t* out) {
    if (!out) return -14;                                         /* -EFAULT */
    if (!g_root_driver || !g_root_driver->statfs) return -38;     /* -ENOSYS */
    return g_root_driver->statfs(out) == 0 ? 0 : -5;              /* -EIO */
}

int vfs_sync(void) {
    g_vfs_dirty = 0;
    if (!g_root_driver || !g_root_driver->sync) return 0;
    return g_root_driver->sync();
}

int vfs_read_file_by_name(const char* path, void* buffer, unsigned int max_bytes) {
    vfs_file_t file;
    if (!buffer || (permissions_is_ready() &&
        permissions_check(path, CYK_PERMISSION_READ) != 0) || vfs_find_file(path, &file) != 0) return -1;
    return vfs_read_at(&file, 0, buffer, max_bytes);
}

int vfs_write_file(const char* path, const void* data, unsigned int length) {
    if (!g_root_driver || !g_root_driver->write_file) return -1;
    int privileged_metadata_write = permissions_is_persisting();
    vfs_file_t existing;
    int was_present = g_root_driver->find_file && g_root_driver->find_file(path, &existing) == 0;
    if (!privileged_metadata_write && permissions_is_ready()) {
        int allowed = was_present
            ? permissions_check(path, CYK_PERMISSION_WRITE)
            : permissions_check_parent(path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC);
        if (allowed != 0) return -1;
    }
    if (was_present) {
        existing.driver = g_root_driver;
        vfs_changing(&existing);
    }
    if (g_root_driver->write_file(path, data, length) != 0) return -1;
    if (!privileged_metadata_write && !was_present && permissions_is_ready() &&
        permissions_create(path, 0666u, 0) != 0) {
        if (g_root_driver->delete_file) (void)g_root_driver->delete_file(path);
        return -1;
    }
    return 0;
}

int vfs_delete_file(const char* path) {
    if (!g_root_driver || !g_root_driver->delete_file) return -1;
    if (permissions_is_ready() &&
        permissions_check_parent(path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) != 0) return -1;
    vfs_changing_path(path);
    if (g_root_driver->delete_file(path) != 0) return -1;
    return !permissions_is_ready() || permissions_remove(path) == 0 ? 0 : -1;
}

int vfs_rename(const char* old_path, const char* new_path) {
    if (!g_root_driver || !g_root_driver->rename) return -38;   /* -ENOSYS */
    vfs_file_t file;
    if (vfs_find_file(old_path, &file) != 0) return -2;          /* -ENOENT */
    unsigned int mode = 0, uid = 0, gid = 0;
    if (permissions_is_ready()) {
        if (permissions_check_parent(old_path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) != 0 ||
            permissions_check_parent(new_path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) != 0)
            return -13;                                          /* -EACCES */
        if (permissions_get(old_path, &mode, &uid, &gid) != 0) return -2;
    }
    vfs_changing(&file);
    vfs_changing_path(new_path);   /* a file replaced by the rename */
    if (g_root_driver->rename(old_path, new_path) != 0) return -5;   /* -EIO */
    if (permissions_is_ready() && permissions_rename(old_path, new_path, mode, uid, gid) != 0) return -5;
    return 0;
}

int vfs_list_directory(const char* path, vfs_dir_callback_t callback) {
    if (!g_root_driver || !g_root_driver->list_directory || !callback) return -1;
    if (permissions_is_ready() && permissions_check(path && path[0] ? path : ".",
            CYK_PERMISSION_READ | CYK_PERMISSION_EXEC) != 0) return -1;
    return g_root_driver->list_directory(path, callback);
}

int vfs_mkdir(const char* path) {
    if (!g_root_driver || !g_root_driver->mkdir) return -1;
    if (permissions_is_ready() &&
        permissions_check_parent(path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) != 0) return -1;
    if (g_root_driver->mkdir(path) != 0) return -1;
    if (permissions_is_ready() && permissions_create(path, 0777u, 1) != 0) {
        if (g_root_driver->rmdir) (void)g_root_driver->rmdir(path);
        return -1;
    }
    return 0;
}

int vfs_rmdir(const char* path) {
    if (!g_root_driver || !g_root_driver->rmdir) return -1;
    if (permissions_is_ready() &&
        permissions_check_parent(path, CYK_PERMISSION_WRITE | CYK_PERMISSION_EXEC) != 0) return -1;
    if (g_root_driver->rmdir(path) != 0) return -1;
    return !permissions_is_ready() || permissions_remove(path) == 0 ? 0 : -1;
}

int vfs_chdir(const char* path) {
    if (!g_root_driver || !g_root_driver->chdir) return -1;
    if (permissions_is_ready() && permissions_check(path, CYK_PERMISSION_EXEC) != 0) return -1;
    return g_root_driver->chdir(path);
}

int vfs_getcwd(char* buffer, unsigned int capacity) {
    if (!g_root_driver || !g_root_driver->getcwd) return -1;
    return g_root_driver->getcwd(buffer, capacity);
}
