#ifndef VFS_H
#define VFS_H

/* The longest absolute path the kernel handles, terminator included: every
 * path buffer in the syscall, permission and ext2 layers is this size, and
 * libc's PATH_MAX matches it. Paths live on 16 KiB kernel stacks, a few
 * buffers deep, so this stays well below Linux's 4096. */
#define VFS_PATH_MAX 512u

typedef struct vfs_driver vfs_driver_t;

typedef struct {
    char name[13];
    unsigned int size;
    unsigned int first_cluster;
    unsigned char attributes;
    unsigned char volume_index;
    const vfs_driver_t* driver;
} vfs_file_t;

typedef void (*vfs_dir_callback_t)(const char* name, unsigned int size, unsigned char is_dir);

/* Space on a mounted file system (statvfs). */
typedef struct {
    unsigned int block_size;
    unsigned int blocks;        /* all data blocks */
    unsigned int free_blocks;
    unsigned int available;     /* free blocks an ordinary user may take */
    unsigned int files;         /* inodes */
    unsigned int free_files;
    unsigned int name_max;
    int read_only;
} vfs_space_t;

struct vfs_driver {
    const char* name;
    int (*mount_root)(void);
    int (*find_file)(const char* path, vfs_file_t* out_file);
    int (*read_at)(const vfs_file_t* file, unsigned int offset, void* buffer, unsigned int length);
    int (*write_file)(const char* path, const void* data, unsigned int length);
    int (*delete_file)(const char* path);
    int (*list_directory)(const char* path, vfs_dir_callback_t callback);
    int (*mkdir)(const char* path);
    int (*rmdir)(const char* path);
    int (*chdir)(const char* path);
    int (*getcwd)(char* buffer, unsigned int capacity);
    /* Optional: write into an existing regular file at an offset, extending
     * it as needed. Returns bytes written or -1. Drivers without it fall
     * back to rewriting the whole file through write_file. */
    int (*write_at)(const vfs_file_t* file, unsigned int offset, const void* data, unsigned int length);
    /* Optional: make completed writes durable (flush the drive's cache). */
    int (*sync)(void);
    /* Optional: move a directory entry (rename(2) semantics). */
    int (*rename)(const char* old_path, const char* new_path);
    /* Optional: set a regular file's size (ftruncate). */
    int (*truncate)(const vfs_file_t* file, unsigned int length);
    /* Optional: size and free space of the volume. */
    int (*statfs)(vfs_space_t* out);
};

int vfs_register_driver(const vfs_driver_t* driver);
/* `hook` hears of every file about to be written, truncated, replaced,
 * renamed or deleted through the VFS (the kernel's file cache). */
void vfs_set_change_hook(void (*hook)(const vfs_file_t* file));
int vfs_mount_root(void);
const char* vfs_current_driver(void);
int vfs_find_file(const char* path, vfs_file_t* out_file);
int vfs_read_file_by_name(const char* path, void* buffer, unsigned int max_bytes);
int vfs_read_at(const vfs_file_t* file, unsigned int offset, void* buffer, unsigned int length);
int vfs_write_file(const char* path, const void* data, unsigned int length);
/* In-place write; the caller has already checked write permission. */
int vfs_can_write_at(const vfs_file_t* file);
int vfs_write_at(const vfs_file_t* file, unsigned int offset, const void* data, unsigned int length);
/* Flushes writes that write_at left in the drive's cache (close, shutdown). */
int vfs_sync(void);
/* Syncs when write_at data has waited a few seconds: call it from places
 * that run often and may do disk I/O (system call entry, the shell's idle
 * loop). */
void vfs_writeback_poll(void);
/* Sets a file's size; the caller has checked write permission. */
int vfs_truncate(const char* path, unsigned int length);
int vfs_delete_file(const char* path);
/* rename(2): 0, or a negative errno. */
int vfs_rename(const char* old_path, const char* new_path);
int vfs_list_directory(const char* path, vfs_dir_callback_t callback);
int vfs_mkdir(const char* path);
int vfs_rmdir(const char* path);
int vfs_chdir(const char* path);
int vfs_getcwd(char* buffer, unsigned int capacity);
/* The root volume's space: 0, or a negative errno. */
int vfs_statfs(vfs_space_t* out);

#endif