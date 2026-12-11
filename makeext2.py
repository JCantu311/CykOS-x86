#!/usr/bin/env python3
"""
makeext2.py - Builds a FAT16 BIOS boot partition and ext2 CykOS root partition.
KERNEL.BIN is installed on FAT16; the complete filesystem tree is installed on ext2.
"""

import sys
import os
import struct
import tempfile
import subprocess
import shutil

APP_SECTION = b".cykos.app"  # CYKWIN_APP metadata (libcykwin/include/cykwin.h)


def keep_program_metadata(content, header, stripped):
    """Carry the program's .cykos.app section (desktop menu metadata, not
    loaded into memory) over to a stripped copy: it is appended with a
    section table of its own (null, .cykos.app, .shstrtab)."""
    shoff, shentsize, shnum, shstrndx = header[6], header[11], header[12], header[13]
    if not shoff or shentsize != 40 or not shnum or shstrndx >= shnum or shoff + shnum * 40 > len(content):
        return
    sections = [struct.unpack_from("<IIIIIIIIII", content, shoff + i * 40) for i in range(shnum)]
    str_off, str_size = sections[shstrndx][4], sections[shstrndx][5]
    names = content[str_off:str_off + str_size]
    for sh in sections:
        name_end = names.find(b"\0", sh[0])
        if name_end < 0 or names[sh[0]:name_end] != APP_SECTION:
            continue
        sh_type, sh_offset, sh_size = sh[1], sh[4], sh[5]
        if sh_size == 0 or sh_offset + sh_size > len(content):
            return
        while len(stripped) % 4:
            stripped.append(0)
        data_at = len(stripped)
        stripped += content[sh_offset:sh_offset + sh_size]
        strtab = b"\0" + APP_SECTION + b"\0.shstrtab\0"
        str_at = len(stripped)
        stripped += strtab
        while len(stripped) % 4:
            stripped.append(0)
        table_at = len(stripped)
        stripped += bytes(40)  # the null section
        stripped += struct.pack("<IIIIIIIIII", 1, sh_type, 0, 0, data_at, sh_size, 0, 0, 4, 0)
        stripped += struct.pack("<IIIIIIIIII", 2 + len(APP_SECTION), 3, 0, 0, str_at, len(strtab), 0, 0, 1, 0)
        struct.pack_into("<I", stripped, 32, table_at)
        struct.pack_into("<HHH", stripped, 46, 40, 3, 2)
        return


def strip_elf_unloaded_tail(content):
    """Drop trailing ELF section/debug metadata while keeping all PT_LOAD bytes.

    The kernel loads applications from program headers and does not consume ELF
    section tables. This keeps large debug tables from making a small app exceed
    the on-disk/application-file limit.
    """
    if len(content) < 52 or content[:7] != b"\x7fELF\x01\x01\x01":
        return content

    try:
        header = struct.unpack_from("<16sHHIIIIIHHHHHH", content, 0)
        elf_type, machine = header[1], header[2]
        phoff, phentsize, phnum = header[5], header[9], header[10]
        if elf_type not in (2, 3) or machine != 3 or phentsize != 32 or not phnum or phnum > 32:
            return content
        if phoff > len(content) or phnum > (len(content) - phoff) // phentsize:
            return content

        load_end = 0
        for index in range(phnum):
            p_type, p_offset, _vaddr, _paddr, p_filesz, _memsz, _flags, _align = \
                struct.unpack_from("<IIIIIIII", content, phoff + index * phentsize)
            if p_type == 1:
                if p_offset > len(content) or p_filesz > len(content) - p_offset:
                    return content
                load_end = max(load_end, p_offset + p_filesz)

        if not load_end or load_end >= len(content):
            return content
        if phoff + phnum * phentsize > load_end:
            return content

        stripped = bytearray(content[:load_end])
        # ELF32 e_shoff, e_shentsize, e_shnum, and e_shstrndx.
        struct.pack_into("<I", stripped, 32, 0)
        struct.pack_into("<HHH", stripped, 46, 0, 0, 0)
        keep_program_metadata(content, header, stripped)
        return bytes(stripped)
    except (struct.error, OverflowError):
        return content

# Paths (as bundled) whose file names keep their case on ext2.
CASE_PRESERVING_DATA = ("usr/etc/", "usr/share/mime/", "usr/share/X11/")


def format_disk(image_path, files_to_add=None, directories_to_add=None):
    if files_to_add is None:
        files_to_add = {}
    if directories_to_add is None:
        directories_to_add = []

    default_mb = 256 if os.path.isdir("toolchain/root") else 80
    # Grow the image with its contents: the files, ext2's 1 KiB blocks and
    # metadata (about 1/8 more), the boot volume, and 96 MiB to spare.
    content_mb = sum(len(data) for data in files_to_add.values()) // (1024 * 1024)
    needed_mb = 1 + 16 + content_mb * 9 // 8 + 96
    default_mb = max(default_mb, (needed_mb + 63) // 64 * 64)
    TOTAL_SIZE_MB = int(os.environ.get("CYKOS_IMAGE_SIZE_MB", str(default_mb)))
    TOTAL_SECTORS = TOTAL_SIZE_MB * 1024 * 1024 // 512

    PARTITION_START_LBA = 2048  # 1 MB offset
    PARTITION_SECTORS = 32768   # 16 MiB FAT16 boot volume; stage2 uses fixed FAT LBAs
    EXT2_START_LBA = PARTITION_START_LBA + PARTITION_SECTORS
    EXT2_SECTORS = TOTAL_SECTORS - EXT2_START_LBA

    BYTES_PER_SECTOR = 512
    SECTORS_PER_CLUSTER = 4     # 2 KB clusters
    RESERVED_SECTORS = 4
    NUM_FATS = 2
    ROOT_ENTRIES = 512          # 512 * 32 = 16,384 bytes = 32 sectors
    ROOT_SECTORS = (ROOT_ENTRIES * 32) // BYTES_PER_SECTOR # 32 sectors
    SECTORS_PER_FAT = 32
    cluster_size = SECTORS_PER_CLUSTER * BYTES_PER_SECTOR
    data_sectors = PARTITION_SECTORS - RESERVED_SECTORS - (NUM_FATS * SECTORS_PER_FAT) - ROOT_SECTORS
    data_clusters = data_sectors // SECTORS_PER_CLUSTER
    fat_clusters = (SECTORS_PER_FAT * BYTES_PER_SECTOR // 2) - 2
    available_clusters = min(data_clusters, fat_clusters)

    directories = {"/"}
    directory_entry_counts = {"/": 0}
    normalized_files = {}

    # Ensure all parent directories exist first
    def ensure_parent_directories(directory_path):
        parts = [part.upper() for part in directory_path.replace("\\\\", "/").split("/") if part]
        parent = "/"
        for component in parts:
            directory = (parent.rstrip("/") + "/" + component) if parent != "/" else "/" + component
            if directory not in directories:
                directories.add(directory)
                directory_entry_counts[directory] = 0
            parent = directory

    # Ensure all parent directories exist for each directory in directories_to_add
    for directory_path in directories_to_add:
        ensure_parent_directories(directory_path)

    for directory_path in directories_to_add:
        parts = [part.upper() for part in directory_path.replace("\\", "/").split("/") if part]
        parent = "/"
        for component in parts:
            directory = (parent.rstrip("/") + "/" + component) if parent != "/" else "/" + component
            if directory not in directories:
                directories.add(directory)
                directory_entry_counts[directory] = 2
                directory_entry_counts[parent] += 1
            parent = directory

    # Ports' run-time data keeps the case of its file names on ext2 (the
    # directories stay upper-case, as the rest of the tree has them): its
    # programs look for names by suffix, such as fontconfig for "*.conf".
    leaf_case = {}
    for file_path, file_data in files_to_add.items():
        parts = [part.upper() for part in file_path.replace("\\", "/").split("/") if part]
        if not parts:
            raise ValueError(f"Invalid empty FAT16 file path: {file_path!r}")
        if file_path.startswith(CASE_PRESERVING_DATA):
            leaf_case["/".join(parts)] = file_path.rsplit("/", 1)[-1]
        parent = "/"
        for component in parts[:-1]:
            directory = (parent.rstrip("/") + "/" + component) if parent != "/" else "/" + component
            if directory not in directories:
                directories.add(directory)
                directory_entry_counts[directory] = 2
                directory_entry_counts[parent] += 1
            parent = directory
        directory_entry_counts[parent] += 1
        normalized_files["/".join(parts)] = file_data

    # Keep the BIOS payload and UEFI fallback loader on FAT16. The complete
    # runtime tree is written to ext2 below and mounted as the root filesystem.
    root_files = normalized_files
    root_directories = directories
    if "KERNEL.BIN" not in root_files:
        raise ValueError("FAT16 boot volume requires KERNEL.BIN")
    boot_paths = {"KERNEL.BIN", "KERNEL.ELF", "EFI/BOOT/BOOTX64.EFI"}
    normalized_files = {path: data for path, data in root_files.items() if path in boot_paths}
    directories = {"/"}
    directory_entry_counts = {"/": 0}
    for file_path in normalized_files:
        parts = file_path.split("/")
        parent = "/"
        for component in parts[:-1]:
            directory = (parent.rstrip("/") + "/" + component) if parent != "/" else "/" + component
            if directory not in directories:
                directories.add(directory)
                directory_entry_counts[directory] = 2  # '.' and '..'
                directory_entry_counts[parent] += 1
            parent = directory
        directory_entry_counts[parent] += 1

    if directory_entry_counts["/"] > ROOT_ENTRIES:
        raise ValueError(f"FAT16 root directory supports {ROOT_ENTRIES} entries, got {directory_entry_counts['/']}")

    required_clusters = 0
    for file_data in normalized_files.values():
        file_bytes = file_data.encode("utf-8") if isinstance(file_data, str) else file_data
        required_clusters += (len(file_bytes) + cluster_size - 1) // cluster_size
    required_clusters += sum((count + cluster_size // 32 - 1) // (cluster_size // 32)
                             for directory, count in directory_entry_counts.items() if directory != "/")
    if required_clusters > available_clusters:
        raise ValueError(
            f"FAT16 data area holds {available_clusters} clusters, but files need {required_clusters}"
        )

    # Open image (or create it) and discard stale overflow from previous builds.
    if not os.path.exists(image_path):
        with open(image_path, "wb") as f:
            f.truncate(TOTAL_SIZE_MB * 1024 * 1024)

    with open(image_path, "r+b") as f:
        f.truncate(TOTAL_SIZE_MB * 1024 * 1024)
        # 1. Update MBR Partition Table at byte 446 (0x1BE) of Sector 0
        f.seek(446)
        mbr_entry = struct.pack(
            "<B3sB3sII",
            0x80,                      # Bootable status
            b"\x00\x02\x00",           # CHS start
            0xEF,                      # Partition Type: EFI System / FAT16 BIOS volume
            b"\xff\xff\xff",           # CHS end
            PARTITION_START_LBA,       # LBA Start
            PARTITION_SECTORS          # Sector Count
        )
        f.write(mbr_entry)

        # The kernel still boots from FAT16, then mounts this ext2 partition as /
        ext2_entry = struct.pack(
            "<B3sB3sII", 0x00, b"\xff\xff\xff", 0x83, b"\xff\xff\xff",
            EXT2_START_LBA, EXT2_SECTORS
        )
        f.write(ext2_entry)

        # Ensure MBR signature at byte 510
        f.seek(510)
        f.write(b"\x55\xAA")

        # 2. Write FAT16 BPB at PARTITION_START_LBA
        part_offset = PARTITION_START_LBA * BYTES_PER_SECTOR
        f.seek(part_offset)

        bpb = bytearray(512)
        # Jump boot code + NOP
        bpb[0:3] = b"\xEB\x3C\x90"
        # OEM identifier
        bpb[3:11] = b"MSWIN4.1"
        # BPB fields
        struct.pack_into("<H", bpb, 11, BYTES_PER_SECTOR)
        struct.pack_into("<B", bpb, 13, SECTORS_PER_CLUSTER)
        struct.pack_into("<H", bpb, 14, RESERVED_SECTORS)
        struct.pack_into("<B", bpb, 16, NUM_FATS)
        struct.pack_into("<H", bpb, 17, ROOT_ENTRIES)
        struct.pack_into("<H", bpb, 19, PARTITION_SECTORS if PARTITION_SECTORS < 65536 else 0)
        struct.pack_into("<B", bpb, 21, 0xF8) # Media descriptor: Hard disk
        struct.pack_into("<H", bpb, 22, SECTORS_PER_FAT)
        struct.pack_into("<H", bpb, 24, 63)   # Sectors per track
        struct.pack_into("<H", bpb, 26, 16)   # Head count
        struct.pack_into("<I", bpb, 28, PARTITION_START_LBA) # Hidden sectors
        struct.pack_into("<I", bpb, 32, PARTITION_SECTORS if PARTITION_SECTORS >= 65536 else 0)

        # Extended BIOS Parameter Block (FAT16)
        struct.pack_into("<B", bpb, 36, 0x80)       # Drive number (0x80 = primary HDD)
        struct.pack_into("<B", bpb, 37, 0x00)       # Reserved
        struct.pack_into("<B", bpb, 38, 0x29)       # Extended boot signature
        struct.pack_into("<I", bpb, 39, 0x20261109) # Volume Serial ID
        bpb[43:54] = b"CYKOS_DISK "                 # Volume Label (11 bytes)
        bpb[54:62] = b"FAT16   "                     # Filesystem Type (8 bytes)
        # Boot signature at end of sector
        bpb[510:512] = b"\x55\xAA"

        f.write(bpb)

        # 3. Initialize FAT1 and FAT2
        fat_size_bytes = SECTORS_PER_FAT * BYTES_PER_SECTOR
        fat = bytearray(fat_size_bytes)
        # Cluster 0: Media descriptor (0xFFF8), Cluster 1: EOF marker (0xFFFF)
        struct.pack_into("<H", fat, 0, 0xFFF8)
        struct.pack_into("<H", fat, 2, 0xFFFF)

        # 4. Initialize root and subdirectory entry storage.
        root_dir_size_bytes = ROOT_SECTORS * BYTES_PER_SECTOR
        root_dir = bytearray(root_dir_size_bytes)
        directory_state = {"/": {"clusters": [], "entry_count": 0}}
        fat_entries = [0] * (fat_size_bytes // 2)
        fat_entries[0] = 0xFFF8
        fat_entries[1] = 0xFFFF
        cluster_data = {}
        next_cluster = 2

        def allocate_cluster():
            nonlocal next_cluster
            if next_cluster >= len(fat_entries):
                raise ValueError("FAT16 allocation exceeded FAT entry capacity")
            cluster = next_cluster
            next_cluster += 1
            fat_entries[cluster] = 0xFFFF
            cluster_data[cluster] = bytearray(cluster_size)
            return cluster

        def make_entry(name, attributes, first_cluster, file_size):
            if name == ".":
                base, ext = b".       ", b"   "
            elif name == "..":
                base, ext = b"..      ", b"   "
            else:
                parts = name.split(".", 1)
                base = parts[0].ljust(8)[:8].encode("ascii")
                ext = parts[1].ljust(3)[:3].encode("ascii") if len(parts) > 1 else b"   "
            entry = bytearray(32)
            entry[0:8] = base
            entry[8:11] = ext
            entry[11] = attributes
            struct.pack_into("<H", entry, 26, first_cluster)
            struct.pack_into("<I", entry, 28, file_size)
            return entry

        def append_directory_entry(directory_path, entry):
            state = directory_state[directory_path]
            entries_per_cluster = cluster_size // 32
            cluster_index = state["entry_count"] // entries_per_cluster
            if directory_path == "/":
                slot = state["entry_count"]
                root_dir[slot * 32:(slot + 1) * 32] = entry
            else:
                if cluster_index >= len(state["clusters"]):
                    cluster = allocate_cluster()
                    if state["clusters"]:
                        fat_entries[state["clusters"][-1]] = cluster
                    state["clusters"].append(cluster)
                cluster = state["clusters"][cluster_index]
                slot = state["entry_count"] % entries_per_cluster
                cluster_data[cluster][slot * 32:(slot + 1) * 32] = entry
            state["entry_count"] += 1

        for directory in sorted(directories - {"/"}, key=lambda value: value.count("/")):
            parent, name = directory.rsplit("/", 1)
            parent = parent or "/"
            directory_state[directory] = {"clusters": [], "entry_count": 0, "parent": parent}
            first_cluster = allocate_cluster()
            directory_state[directory]["clusters"].append(first_cluster)
            append_directory_entry(directory, make_entry(".", 0x10, first_cluster, 0))
            parent_cluster = directory_state[parent]["clusters"][0] if parent != "/" else 0
            append_directory_entry(directory, make_entry("..", 0x10, parent_cluster, 0))
            append_directory_entry(parent, make_entry(name, 0x10, first_cluster, 0))

        # 5. Calculate data area start
        data_start_lba = PARTITION_START_LBA + RESERVED_SECTORS + (NUM_FATS * SECTORS_PER_FAT) + ROOT_SECTORS
        data_offset = data_start_lba * BYTES_PER_SECTOR

        # 6. Allocate and inject files.
        for file_path, file_data in normalized_files.items():
            if isinstance(file_data, str):
                file_bytes = file_data.encode("utf-8")
            else:
                file_bytes = file_data

            parent, _, file_name = file_path.rpartition("/")
            parent = "/" + parent if parent else "/"
            file_size = len(file_bytes)
            first_cluster = 0
            previous_cluster = 0
            for offset in range(0, file_size, cluster_size):
                cluster = allocate_cluster()
                if first_cluster == 0:
                    first_cluster = cluster
                if previous_cluster:
                    fat_entries[previous_cluster] = cluster
                previous_cluster = cluster
                chunk = file_bytes[offset:offset + cluster_size]
                cluster_data[cluster][:len(chunk)] = chunk

            append_directory_entry(parent, make_entry(file_name, 0x20, first_cluster, file_size))

        for cluster, data in cluster_data.items():
            f.seek(data_offset + (cluster - 2) * cluster_size)
            f.write(data)

        for index, value in enumerate(fat_entries):
            struct.pack_into("<H", fat, index * 2, value)

        for state in directory_state.values():
            clusters = state["clusters"]
            if clusters:
                for previous, following in zip(clusters, clusters[1:]):
                    fat_entries[previous] = following
                fat_entries[clusters[-1]] = 0xFFFF
        for index, value in enumerate(fat_entries):
            struct.pack_into("<H", fat, index * 2, value)

        # Write FAT1
        fat1_offset = (PARTITION_START_LBA + RESERVED_SECTORS) * BYTES_PER_SECTOR
        f.seek(fat1_offset)
        f.write(fat)

        # Write FAT2
        fat2_offset = fat1_offset + fat_size_bytes
        f.seek(fat2_offset)
        f.write(fat)

        # Write Root Directory
        root_dir_offset = fat2_offset + fat_size_bytes
        f.seek(root_dir_offset)
        f.write(root_dir)

    # Build the ext2 root partition from the exact same logical tree. mke2fs and
    # debugfs operate on a temporary filesystem image, which is then embedded at
    # the Linux partition's LBA so host-side tools never mount the disk image.
    if not shutil.which("mke2fs") or not shutil.which("debugfs"):
        raise RuntimeError("ext2 image creation requires mke2fs and debugfs (e2fsprogs)")
    with tempfile.TemporaryDirectory(prefix="cykos-ext2-") as temp_dir:
        ext2_path = os.path.join(temp_dir, "root.ext2")
        with open(ext2_path, "wb") as ext2_file:
            ext2_file.truncate(EXT2_SECTORS * BYTES_PER_SECTOR)
        subprocess.run([
            "mke2fs", "-q", "-F", "-t", "ext2", "-b", "1024", "-I", "256",
            "-O", "filetype,sparse_super,large_file,^dir_index", ext2_path
        ], check=True)
        command_file = os.path.join(temp_dir, "debugfs.cmd")
        commands = []
        for directory in sorted(root_directories, key=lambda item: (item.count("/"), item)):
            if directory != "/":
                commands.append(f"mkdir {directory}")
        ext2_files = dict(root_files)
        for file_path, file_data in root_files.items():
            parent, _, leaf = file_path.rpartition("/")
            stem, suffix = os.path.splitext(leaf)
            if suffix == ".DRV" and len(stem) > 8:
                short_leaf = stem[:8] + suffix
                ext2_files[(parent + "/" if parent else "") + short_leaf] = file_data
        for index, (file_path, file_data) in enumerate(ext2_files.items()):
            if file_path in leaf_case:
                file_path = file_path.rpartition("/")[0] + "/" + leaf_case[file_path]
            host_path = os.path.join(temp_dir, f"file-{index}")
            with open(host_path, "wb") as staged:
                staged.write(file_data.encode("utf-8") if isinstance(file_data, str) else file_data)
            commands.append(f"write {host_path} /{file_path}")
        with open(command_file, "w", encoding="utf-8") as command_stream:
            command_stream.write("\n".join(commands) + "\n")
        result = subprocess.run(
            ["debugfs", "-w", "-f", command_file, ext2_path],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True
        )
        if result.returncode != 0 or "Could not" in result.stdout or "File not found" in result.stdout:
            raise RuntimeError(f"debugfs failed while populating ext2 root:\n{result.stdout}")
        with open(ext2_path, "rb") as ext2_file, open(image_path, "r+b") as disk:
            disk.seek(EXT2_START_LBA * BYTES_PER_SECTOR)
            while True:
                chunk = ext2_file.read(1024 * 1024)
                if not chunk:
                    break
                disk.write(chunk)

    print(f"[makeext2] FAT16 boot volume: LBA {PARTITION_START_LBA}, {PARTITION_SECTORS} sectors.")
    print(f"[makeext2] ext2 root volume: LBA {EXT2_START_LBA}, {EXT2_SECTORS} sectors.")
    print(f"[makeext2] FAT16 contains BIOS and UEFI boot files; ext2 contains {len(root_files)} root file(s). Total image size: {TOTAL_SIZE_MB}MB.")

if __name__ == "__main__":
    target_img = sys.argv[1] if len(sys.argv) > 1 else "bin/images/os_image.bin"
    
    with open(os.path.join("bin", "KERNEL.BIN"), "rb") as kernel_file:
        kernel_bytes = kernel_file.read()
    sample_files = {
        "KERNEL.BIN": kernel_bytes,
        "USR/SHARE/DOC/README.TXT": "Welcome to CykOS!\next2 root filesystem initialized successfully.\n",
        "BOOT/MODULES.CFG": "# CykOS Boot-Time Kernel Module List\n/BOOT/DRIVERS/CYKEYBRD.DRV\n/BOOT/DRIVERS/CYKDISK.DRV\n/BOOT/DRIVERS/CYSOUND.DRV\n/BOOT/DRIVERS/CYDISPLA.DRV\n",
        # Create the log entry at format time; boot then overwrites this file.
        "VAR/LOG/LOG.TXT": "",
    }

    uefi_kernel_path = os.path.join("bin", "KERNEL.ELF")
    uefi_loader_path = os.path.join("bin", "BOOTX64.EFI")
    if os.path.isfile(uefi_kernel_path) and os.path.isfile(uefi_loader_path):
        with open(uefi_kernel_path, "rb") as uefi_kernel:
            sample_files["KERNEL.ELF"] = uefi_kernel.read()
        with open(uefi_loader_path, "rb") as uefi_loader:
            sample_files["EFI/BOOT/BOOTX64.EFI"] = uefi_loader.read()

    lua_smoke_path = os.path.join("ports", "lua", "tests", "smoke.lua")
    if os.path.isfile(lua_smoke_path):
        with open(lua_smoke_path, "r", encoding="utf-8") as lua_test:
            sample_files["USR/BIN/TESTS/LUASMOKE.LUA"] = lua_test.read()

    # Prefer the manifest-derived module list generated by make.sh.
    ca_bundle_path = os.path.join("third_party", "ca-certificates", "cacert.pem")
    if os.path.exists(ca_bundle_path):
        with open(ca_bundle_path, "rb") as ca_file:
            sample_files["ETC/SSL/CA-CERTIFICATES.CRT"] = ca_file.read()

    wgetrc_path = os.path.join("ports", "wget", "wgetrc")
    if os.path.exists(wgetrc_path):
        with open(wgetrc_path, "r", encoding="utf-8") as rc_file:
            sample_files["ETC/wgetrc"] = rc_file.read()

    links_cfg_path = os.path.join("ports", "links", "links.cfg")
    if os.path.exists(links_cfg_path):
        with open(links_cfg_path, "r", encoding="utf-8") as cfg_file:
            sample_files["ETC/links.cfg"] = cfg_file.read()

    module_cfg_path = os.path.join("bin", "MODULES.CFG")
    if os.path.isfile(module_cfg_path):
        with open(module_cfg_path, "r", encoding="utf-8") as cfg_file:
            sample_files["BOOT/MODULES.CFG"] = cfg_file.read()

    # Load USERCMDS.LST if present on host, otherwise use default
    if os.path.exists("USERCMDS.LST"):
        with open("USERCMDS.LST", "r") as f:
            sample_files["ETC/USERCMDS.LST"] = f.read()
    else:
        sample_files["ETC/USERCMDS.LST"] = "# CykOS External User Commands\nedit /USR/BIN/EDIT.BIN\nvi /USR/BIN/EDIT.BIN\n"

    # Optional CykShell startup command list, installed in the standard config dir.
    autoexec_path = "AUTOEXEC.SHE"
    if os.path.exists(autoexec_path):
        with open(autoexec_path, "r", encoding="utf-8") as autoexec_file:
            sample_files["ETC/AUTOEXEC.SHE"] = autoexec_file.read()
    else:
        sample_files["ETC/AUTOEXEC.SHE"] = (
            "# CykOS startup commands for CykShell.\n"
            "# One command per line; lines beginning with # are ignored.\n"
        )

    # Keep diagnostics and demonstration programs separate from normal apps.
    test_binaries = {
        "HELLO.BIN", "SYSDEMO.BIN", "POSIXTEST.BIN", "SOUNDTEST.BIN", "GFXDEMO.BIN", "NETTEST.BIN", "TERMTEST.BIN", "AUDIOTEST.BIN", "PIPETEST.BIN", "TIMETEST.BIN", "TLSTEST.BIN", "GFXHIRES.BIN", "MOUSETEST.BIN", "FBTEST.BIN", "INPUTTEST.BIN", "SHMTEST.BIN", "UNIXTEST.BIN", "PTYTEST.BIN", "GFXTEST.BIN", "WINTEST.BIN",
        "IDPROBE.BIN", "SYSTEST.BIN", "THREADTEST.BIN", "CXXTEST.BIN", "CXXTHR.BIN", "EGLTEST.BIN", "DYNTEST.BIN"
    }

    # Automatically scan bin/ and apps/bin/ for all user binaries
    search_dirs = ["bin", os.path.join("bin", "DRIVERS"), os.path.join("apps", "bin")]
    for sdir in search_dirs:
        if os.path.exists(sdir):
            for fname in os.listdir(sdir):
                fpath = os.path.join(sdir, fname)
                if os.path.isfile(fpath):
                    target_name = fname.upper()
                    # Skip disk image and build artifacts
                    if target_name in ["OS_IMAGE.BIN", "CYKOS_BIN.BIN", "KERNEL.BIN", "KERNEL.MAP", "KERNEL_SYMS.LD", "KERNEL.ELF", "STAGE2.BIN", "MBR.BIN"]:
                        continue
                    ext = os.path.splitext(fname)[1].upper()
                    if ext in [".BIN", ".COM", ".DRV", ".WAD", ".SO", ".SF2"]:
                        if ext == ".WAD":
                            destination = f"USR/SHARE/GAMES/DOOM/{target_name}"
                        elif ext == ".SF2":
                            destination = f"USR/SHARE/SOUNDFONTS/{target_name}"
                        elif ext == ".DRV":
                            destination = f"BOOT/DRIVERS/{target_name}"
                        elif ext == ".SO":
                            destination = f"USR/LIB/{target_name}"
                        elif target_name == "SHELL.BIN":
                            destination = f"BIN/{target_name}"
                        elif target_name in test_binaries:
                            destination = f"USR/BIN/TESTS/{target_name}"
                        else:
                            destination = f"USR/BIN/{target_name}"

                        # bin/ contains artifacts from this clean build. Keep
                        # them when the legacy apps/bin directory also has an
                        # older copy with the same installed path.
                        if destination in sample_files:
                            print(f"[makeext2] Keeping earlier build artifact for {destination}; skipping {fpath}")
                            continue

                        with open(fpath, "rb") as bf:
                            content = bf.read()
                            if ext in [".BIN", ".COM"] and len(content) > 524288:
                                original_size = len(content)
                                content = strip_elf_unloaded_tail(content)
                                if len(content) < original_size:
                                    print(f"[makeext2] Removed non-loadable ELF tail from {fname}: "
                                          f"{original_size} -> {len(content)} bytes")
                            if len(content) == 0:
                                print(f"[makeext2] Warning: Skipping 0-byte file: {fname}")
                                continue
                            if ext in [".BIN", ".COM"] and len(content) > 33554432:
                                print(f"[makeext2] Warning: Skipping application larger than 32 MiB: {fname} ({len(content)} bytes)")
                                continue
                            sample_files[destination] = content
                            if ext == ".WAD":
                                print(f"[makeext2] Bundled Doom game data: {target_name} ({len(content)} bytes)")
                            elif ext == ".SF2":
                                print(f"[makeext2] Bundled SoundFont: {target_name} ({len(content)} bytes)")
                            else:
                                print(f"[makeext2] Bundled Level 4 application: {target_name} ({len(content)} bytes)")

    # POSIX programs (make, system(), scripts) run the shell as /bin/sh.
    if "USR/BIN/SH.BIN" in sample_files:
        sample_files["BIN/SH"] = sample_files["USR/BIN/SH.BIN"]
        # sh also runs its builtins as programs when called by their names
        # (make runs "echo ..." without a shell). Like the toolchain's GCC and
        # AS they carry no .BIN suffix: make's PATH search adds none.
        for tool in ["ECHO", "PRINTF", "TEST", "[", "TRUE", "FALSE", "PWD"]:
            sample_files[f"USR/BIN/{tool}"] = sample_files["USR/BIN/SH.BIN"]

    directories = ["BIN", "BOOT/DRIVERS", "ETC", "ETC/SSL", "HOME/USER", "MNT", "TMP", "USR/BIN", "USR/BIN/TESTS", "USR/LIB", "USR/SHARE/DOC", "USR/SHARE/GAMES/DOOM", "USR/SHARE/SOUNDFONTS", "VAR/LOG", "usr", "usr/bin", "usr/include", "usr/lib", "usr/libexec", "tmp"]
    dir_set = set(directories)

    def ensure_parent_dirs(rel_path):
        parts = rel_path.split("/")[:-1]
        cur = ""
        for p in parts:
            cur = f"{cur}/{p}" if cur else p
            if cur not in dir_set:
                dir_set.add(cur)
                directories.append(cur)

    # Bundle CykOS C headers & runtime libraries into /usr/include and /usr/lib
    if os.path.isdir("libc/include"):
        for root_dir, _, files in os.walk("libc/include"):
            for fname in files:
                fpath = os.path.join(root_dir, fname)
                rel = os.path.relpath(fpath, "libc/include").replace("\\", "/")
                dest = f"usr/include/{rel}"
                ensure_parent_dirs(dest)
                with open(fpath, "rb") as hf:
                    sample_files[dest] = hf.read()

    # Fonts (Spleen PSF files) and the reference images of gfxtest.
    font_dir = "third_party/spleen-2.1.0"
    if os.path.isdir(font_dir):
        for fname in sorted(os.listdir(font_dir)):
            if fname.endswith(".psfu") or fname == "LICENSE":
                dest = f"usr/share/fonts/{fname}" if fname != "LICENSE" else "usr/share/fonts/LICENSE.SPLEEN"
                ensure_parent_dirs(dest)
                with open(os.path.join(font_dir, fname), "rb") as ff:
                    sample_files[dest] = ff.read()
    # DejaVu TrueType fonts, used by NetSurf through FreeType.
    dejavu_dir = "third_party/dejavu-fonts-2.37"
    if os.path.isdir(dejavu_dir):
        for fname in sorted(os.listdir(dejavu_dir)):
            dest = f"usr/share/fonts/dejavu/{fname}" if fname != "LICENSE" else "usr/share/fonts/dejavu/LICENSE.DEJAVU"
            ensure_parent_dirs(dest)
            with open(os.path.join(dejavu_dir, fname), "rb") as ff:
                sample_files[dest] = ff.read()
    if os.path.isdir("tests/gfx"):
        for fname in sorted(os.listdir("tests/gfx")):
            if not fname.endswith(".py"):
                dest = f"usr/share/tests/gfx/{fname}"
                ensure_parent_dirs(dest)
                with open(os.path.join("tests/gfx", fname), "rb") as af:
                    sample_files[dest] = af.read()
    # Desktop configuration (launcher menu, session settings).
    if os.path.isdir("data/cykde"):
        for fname in sorted(os.listdir("data/cykde")):
            fpath = os.path.join("data/cykde", fname)
            if os.path.isfile(fpath):
                ensure_parent_dirs(f"ETC/cykde/{fname}")
                with open(fpath, "rb") as cf:
                    sample_files[f"ETC/cykde/{fname}"] = cf.read()
    if os.path.isdir("data/wallpapers"):
        for fname in sorted(os.listdir("data/wallpapers")):
            if not fname.endswith(".py"):
                dest = f"usr/share/wallpapers/{fname}"
                ensure_parent_dirs(dest)
                with open(os.path.join("data/wallpapers", fname), "rb") as wf:
                    sample_files[dest] = wf.read()
    # NetSurf's resources (Messages, stylesheets, Choices), collected by
    # ports/netsurf/build.sh.
    netsurf_res = os.path.join("bin", "netsurf", "res")
    if os.path.isdir(netsurf_res):
        for fname in sorted(os.listdir(netsurf_res)):
            dest = f"usr/share/netsurf/{fname}"
            ensure_parent_dirs(dest)
            with open(os.path.join(netsurf_res, fname), "rb") as nf:
                sample_files[dest] = nf.read()
    for header in ("libcykgfx/include/cykgfx.h", "libcykwin/include/cykwin.h", "libcykwin/include/cykwin_protocol.h",
                   "libcykwin/include/cykui.h"):
        if os.path.isfile(header):
            with open(header, "rb") as hf:
                sample_files["usr/include/" + os.path.basename(header)] = hf.read()

    for src_path, dest_path in [
        ("bin/libcykgfx.a", "usr/lib/libcykgfx.a"),
        ("bin/libcykwin.a", "usr/lib/libcykwin.a"),
        ("bin/libpng.a", "usr/lib/libpng.a"),
        ("bin/libjpeg.a", "usr/lib/libjpeg.a"),
        ("bin/libwebp.a", "usr/lib/libwebp.a"),
        ("bin/libz.a", "usr/lib/libz.a"),
        ("bin/libc.a", "usr/lib/libc.a"),
        ("bin/libc_objs/crt0.o", "usr/lib/crt0.o"),
        ("toolchain/cykos-high.ld", "usr/lib/cykos-high.ld"),
        # Dynamic linking with the native GCC (-specs=cykos-dynamic.specs):
        # the specs and the two libgcc variants it names, as in the cross
        # toolchain's sysroot (build-cross-toolchain.sh sysroot).
        ("toolchain/cykos-dynamic.specs", "usr/lib/cykos-dynamic.specs"),
        ("toolchain/cross/sysroot/usr/lib/libgcc_shlib.a", "usr/lib/libgcc_shlib.a"),
        ("toolchain/cross/sysroot/usr/lib/libgcc_unwind.a", "usr/lib/libgcc_unwind.a"),
    ]:
        if os.path.isfile(src_path):
            ensure_parent_dirs(dest_path)
            with open(src_path, "rb") as lf:
                sample_files[dest_path] = lf.read()
    # libc holds the maths, threads, clock and dlopen functions; -lm,
    # -lpthread, -lrt and -ldl must still find a library.
    for lib in ("m", "pthread", "rt", "dl"):
        sample_files.setdefault(f"usr/lib/lib{lib}.a", b"!<arch>\n")

    # Git, cross-built by ports/git/build.sh into bin/git/stage.
    git_stage = os.path.join("bin", "git", "stage")
    if os.path.isdir(git_stage):
        git_count = 0
        for root_dir, _, files in os.walk(git_stage):
            for fname in files:
                fpath = os.path.join(root_dir, fname)
                rel = os.path.relpath(fpath, git_stage).replace("\\", "/")
                if rel.startswith("usr/share/man/") or rel.startswith("usr/share/doc/"):
                    continue
                ensure_parent_dirs(rel)
                with open(fpath, "rb") as gf:
                    sample_files[rel] = gf.read()
                git_count += 1
        print(f"[makeext2] Bundled {git_count} Git file(s) from {git_stage}.")

    # Bundle the native toolchain (Binutils + GCC): GCC 16 with C++ from
    # toolchain/build-native-toolchain.sh when it has been built, otherwise
    # the older C-only GCC in toolchain/root.
    native_root = "toolchain/native-root" if os.path.isdir("toolchain/native-root/usr/bin") else "toolchain/root"
    if os.path.isdir(native_root):
        tc_count = 0
        for root_dir, _, files in os.walk(native_root):
            for fname in files:
                fpath = os.path.join(root_dir, fname)
                rel = os.path.relpath(fpath, native_root).replace("\\", "/")
                ensure_parent_dirs(rel)
                with open(fpath, "rb") as tf:
                    sample_files[rel] = tf.read()
                tc_count += 1
        print(f"[makeext2] Bundled {tc_count} toolchain file(s) from {native_root}.")

    # Programs from the ports in toolchain/ports-root (ports/lib.sh), such
    # as jsc. Only CykOS executables: the libraries and headers there are
    # for building, and usr/bin also holds build scripts like icu-config.
    # usr/libexec holds helper programs that other programs start, such as
    # WebKit's web and network processes (usr/libexec/wpe-webkit-2.0).
    ports_usr = "toolchain/ports-root/usr"
    for sub in ("bin", "libexec"):
        ports_dir = os.path.join(ports_usr, sub)
        if not os.path.isdir(ports_dir):
            continue
        port_count = 0
        for root_dir, _dirs, fnames in os.walk(ports_dir):
            for fname in sorted(fnames):
                fpath = os.path.join(root_dir, fname)
                if not os.path.isfile(fpath):
                    continue
                with open(fpath, "rb") as pf:
                    if pf.read(4) != b"\x7fELF":
                        continue
                    pf.seek(0)
                    data = pf.read()
                rel = "usr/" + os.path.relpath(fpath, ports_usr).replace("\\", "/")
                ensure_parent_dirs(rel)
                sample_files[rel] = data
                port_count += 1
        print(f"[makeext2] Bundled {port_count} program(s) from {ports_dir}.")

    # Port data read at run time: configuration under usr/etc, such as
    # fontconfig's fonts.conf (its sysconfdir is /usr/etc), the
    # shared-mime-info database that GLib and WebKit use to type files, and
    # the X Window System's data (XKB keyboard descriptions, Xlib's locale
    # tables, app-defaults, twm's configuration), ICU's data file and the
    # fallback fonts of ports/fonts (CJK, Indic, Thai, emoji).
    for sub in ("etc", "share/mime", "share/X11", "share/icu", "share/fonts"):
        data_dir = os.path.join(ports_usr, sub)
        if not os.path.isdir(data_dir):
            continue
        data_count = 0
        for root_dir, _dirs, fnames in os.walk(data_dir):
            for fname in sorted(fnames):
                fpath = os.path.join(root_dir, fname)
                if not os.path.isfile(fpath):
                    continue
                rel = "usr/" + os.path.relpath(fpath, ports_usr).replace("\\", "/")
                ensure_parent_dirs(rel)
                with open(fpath, "rb") as df:
                    sample_files[rel] = df.read()
                data_count += 1
        print(f"[makeext2] Bundled {data_count} data file(s) from {data_dir}.")

    # Shared port libraries are loaded by the kernel ELF loader from /USR/LIB.
    ports_lib = "toolchain/ports-root/usr/lib"
    if os.path.isdir(ports_lib):
        library_count = 0
        for fname in sorted(os.listdir(ports_lib)):
            if ".so" not in fname:
                continue
            fpath = os.path.join(ports_lib, fname)
            if not os.path.isfile(fpath):
                continue
            with open(fpath, "rb") as sf:
                data = sf.read()
            if not data.startswith(b"\x7fELF"):
                continue
            dest = f"USR/LIB/{fname.upper()}"
            ensure_parent_dirs(dest)
            sample_files[dest] = data
            library_count += 1
        # Modules that programs load from a directory of their own, such as
        # WebKit's injected bundle, which its web process loads at start.
        for sub in ("wpe-webkit-2.0/injected-bundle",):
            module_dir = os.path.join(ports_lib, sub)
            if not os.path.isdir(module_dir):
                continue
            for fname in sorted(os.listdir(module_dir)):
                fpath = os.path.join(module_dir, fname)
                if ".so" not in fname or not os.path.isfile(fpath):
                    continue
                with open(fpath, "rb") as sf:
                    data = sf.read()
                if not data.startswith(b"\x7fELF"):
                    continue
                dest = f"usr/lib/{sub}/{fname}"
                ensure_parent_dirs(dest)
                sample_files[dest] = data
                library_count += 1
        print(f"[makeext2] Bundled {library_count} shared port library file(s) from {ports_lib}.")

    format_disk(target_img, sample_files, directories)

