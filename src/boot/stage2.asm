[bits 16]
org 0x8000
; The FAT16 geometry is read from the boot partition's BPB at run time, so
; the loader keeps working if makeext2.py changes the layout.
%define MBR_TABLE 0x7DBE           ; partition table of the MBR still at 0x7C00
%define LOAD_SEG 0x1000
%define SCRATCH 0x7000
start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7A00
    sti
    ; Clear the live-CD handoff area on normal disk boots.
    mov dword [0x04F0], 0
    mov dword [0x04F4], 0
    mov dword [0x04F8], 0
    mov dword [0x04EC], 0
    mov [drive], dl
    call e820
    ; Find the boot volume: the first FAT16 or EFI System partition (types
    ; 04h, 06h, 0Eh, EFh; makeext2.py writes EFh).
    mov si, MBR_TABLE
    mov cx, 4
.part:
    mov al, [si+4]
    cmp al, 0xEF
    je .part_found
    cmp al, 0x04
    je .part_found
    cmp al, 0x06
    je .part_found
    cmp al, 0x0E
    je .part_found
    add si, 16
    loop .part
    jmp fail
.part_found:
    mov eax, [si+8]                 ; first LBA
    mov word [dap_offset], SCRATCH
    mov word [dap_segment], 0
    push eax
    call read_sector
    pop edx                         ; partition start
    jc fail
    cmp word [SCRATCH+510], 0xAA55
    jne fail
    cmp word [SCRATCH+11], 512      ; bytes per sector
    jne fail
    mov al, [SCRATCH+13]            ; sectors per cluster
    test al, al
    jz fail
    mov [cluster_size], al
    movzx eax, word [SCRATCH+14]    ; reserved sectors
    add eax, edx
    mov [fat_lba], eax
    movzx ecx, byte [SCRATCH+16]    ; number of FATs
    movzx edx, word [SCRATCH+22]    ; sectors per FAT
    test ecx, ecx
    jz fail
    test edx, edx
    jz fail
    imul ecx, edx
    add eax, ecx
    mov [root_lba], eax
    movzx ecx, word [SCRATCH+17]    ; root directory entries
    add ecx, 15
    shr ecx, 4                      ; 16 entries per sector
    jz fail
    mov [root_sectors], cx
    add eax, ecx
    mov [data_lba], eax
.root_read:
    mov eax, [root_lba]
    mov word [dap_offset], SCRATCH
    mov word [dap_segment], 0
    call read_sector
    jc fail
    mov si, SCRATCH
    mov cx, 16
.find:
    cmp byte [si], 0
    je fail
    cmp byte [si], 0xE5
    je .skip
    test byte [si+11], 0x18
    jnz .skip
    push si
    push cx
    mov di, filename
    mov cx, 11
    repe cmpsb
    pop cx
    pop si
    je .found
.skip:
    add si, 32
    loop .find
    inc dword [root_lba]
    dec word [root_sectors]
    jnz .root_read
    jmp fail
.found:
    mov ax, [si+26]
    mov [cluster], ax
    mov eax, [si+28]
    test eax, eax
    jz fail
    cmp eax, 0x80000
    ja fail
    add eax, 511
    shr eax, 9
    mov [remaining], eax
    mov word [dest_seg], LOAD_SEG
.cluster:
    cmp dword [remaining], 0
    je .enter_pm
    movzx eax, word [cluster]
    cmp eax, 2
    jb fail
    sub eax, 2
    movzx ecx, byte [cluster_size]
    imul eax, ecx
    add eax, [data_lba]
    mov [sector_lba], eax
    mov al, [cluster_size]
    mov [cluster_sectors], al
.read_cluster:
    cmp dword [remaining], 0
    je .enter_pm
    mov word [dap_offset], 0
    mov ax, [dest_seg]
    mov [dap_segment], ax
    mov eax, [sector_lba]
    call read_sector
    jc fail
    inc dword [sector_lba]
    add word [dest_seg], 0x20
    dec dword [remaining]
    dec byte [cluster_sectors]
    jnz .read_cluster
    ; The requested file may end exactly on a cluster boundary. In that case
    ; the remaining-sector count is already zero and the FAT entry is the
    ; normal 0xFFFF end marker, not another cluster to follow.
    cmp dword [remaining], 0
    je .enter_pm
    movzx eax, word [cluster]
    shl eax, 1
    mov edx, eax
    and dx, 511
    mov [fat_offset], dx
    shr eax, 9
    add eax, [fat_lba]
    mov word [dap_offset], SCRATCH
    mov word [dap_segment], 0
    call read_sector
    jc fail
    mov si, [fat_offset]
    mov ax, [SCRATCH+si]
    cmp ax, 0xFFF0
    jae fail
    mov [cluster], ax
    jmp .cluster
.enter_pm:
    cli
    lgdt [gdtr]
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp 0x08:pm_entry
fail:
    mov si, fail_text
.print:
    lodsb
    test al, al
    jz .halt
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    jmp .print
.halt:
    cli
    hlt
    jmp .halt
; Reads sector EAX into dap_segment:dap_offset; CF set on failure. Real
; drives (USB sticks especially) can fail a first read: reset and retry.
read_sector:
    mov [dap_lba], eax
    mov dword [dap_lba+4], 0
    mov byte [retries], 3
.try:
    mov word [dap_count], 1         ; the BIOS may change it on failure
    mov si, dap
    mov ah, 0x42
    mov dl, [drive]
    int 0x13
    jnc .done
    xor ah, ah                      ; reset the drive
    mov dl, [drive]
    int 0x13
    dec byte [retries]
    jnz .try
    stc
.done:
    ret
e820:
    mov dword [0x04FC], 0
    xor ebx, ebx
    mov di, 0x0500
.next:
    cmp dword [0x04FC], 64          ; E820_ENTRY_LIMIT in src/kernel/e820.h
    jae .done
    mov dword [es:di+20], 1
    mov eax, 0xE820
    mov edx, 0x534D4150
    mov ecx, 24
    int 0x15
    jc .done
    cmp eax, 0x534D4150
    jne .done
    cmp ecx, 20
    jb .done
    add di, 24
    inc dword [0x04FC]
    test ebx, ebx
    jnz .next
.done:
    ret
drive: db 0
root_lba: dd 0
root_sectors: dw 0
fat_lba: dd 0
data_lba: dd 0
cluster_size: db 0
retries: db 0
filename: db 'KERNEL  BIN'
fail_text: db 'CykOS: kernel FAT16 load failed', 0
cluster: dw 0
fat_offset: dw 0
dest_seg: dw 0
remaining: dd 0
sector_lba: dd 0
cluster_sectors: db 0
align 4
dap:
    db 0x10, 0
dap_count: dw 1
dap_offset: dw 0
dap_segment: dw 0
dap_lba: dd 0
    dd 0
align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
gdtr:
    dw 23
    dd gdt
[bits 32]
pm_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    ; Keep the downward-growing kernel stack above the shell load area. The
    ; kernel heap starts at 0x400000 and grows upward from this boundary.
    mov esp, 0x400000
    jmp 0x00010000
