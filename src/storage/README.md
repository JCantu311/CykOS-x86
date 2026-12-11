# Storage and filesystems

`src/storage/` holds the disk drivers (IDE in `ata.c`, AHCI, NVMe), the
filesystems (ext2, FAT16, FAT32) and the VFS that mounts them (`vfs.c`).

## Filesystems

The VFS probes registered filesystem drivers and mounts the first supported volume. The ext2 backend is registered before FAT16/FAT32 and probes MBR Linux partitions (type `0x83`); it supports 1 KiB blocks, ordinary ext2 directory entries, sparse-file reads, and direct, single-, double- and triple-indirect file blocks, so files can grow to the 4 GiB a 32-bit size allows. It supports file creation, whole-file replacement, deletion, directory creation, and removal of empty directories. Whole-file replacement writes a new inode and switches the directory entry after the new contents are ready; failed cleanup places the mount into a write-protected state. This reduces exposure to interrupted rewrites and reports later writes as failures. It does not provide power-loss atomicity: ext2 metadata updates have no journal or recovery pass. The driver uses compatibility case-insensitive path lookup and rejects unsupported feature flags. The image builder creates an 80 MiB disk when no bundled toolchain is present, and a 256 MiB disk when it is bundled. The FAT16 BIOS boot partition contains the boot files, and the ext2 root partition contains the complete OS tree. The bootloader still loads the kernel from FAT16; after startup, ext2 provides `/`. FAT16 root mounting remains as a legacy fallback for older disk images. Building the image requires `mke2fs` and `debugfs` from e2fsprogs.

Filesystem code should implement the `vfs_driver_t` operations in `vfs.h` and register its driver in `vfs_mount_root()` in `vfs.c`. Existing FAT16 entry points remain available for compatibility, but kernel, shell, and bundled app I/O use the VFS.
