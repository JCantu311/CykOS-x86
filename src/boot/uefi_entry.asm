[bits 32]

section .multiboot align=8
global multiboot2_header
multiboot2_header:
    dd 0xE85250D6                 ; Multiboot2 header magic
    dd 0                          ; i386 protected-mode entry
    dd multiboot2_header_end - multiboot2_header
    dd -(0xE85250D6 + (multiboot2_header_end - multiboot2_header))
    dw 0, 0
    dd 8
multiboot2_header_end:

section .text.uefi_entry
global multiboot_entry
extern kernel_main
extern __bss_start
extern __bss_end

%define MULTIBOOT2_BOOT_MAGIC 0x36D76289
%define MULTIBOOT_INFO_ADDR   0x000004E0
%define MULTIBOOT_DISK_MAGIC  0x554B5943
%define MULTIBOOT_MODE_ADDR   0x000004EC
%define MULTIBOOT_MODE_MAGIC  0x49464555
%define E820_COUNT_ADDR       0x000004FC
%define E820_MAP_ADDR         0x00000500
%define E820_LIMIT            64 ; E820_ENTRY_LIMIT in src/kernel/e820.h
; GRUB knows nothing of the kernel's stack (0x180000-0x400000) and heap
; (0x400000-0x800000): the Multiboot information and the live disk image
; module may lie there. They are moved out before either is used.
%define KERNEL_STACK_BOTTOM   0x00180000
%define KERNEL_HEAP_END       0x00800000 ; HEAP_MAX_ADDR in src/kernel/heap.h
%define LIVE_RAMDISK_BASE     0x02000000 ; as in src/storage/ext2.c
%define MB_INFO_COPY_SIZE     16384

multiboot_entry:
    cli
    cld
    mov dword [MULTIBOOT_MODE_ADDR], MULTIBOOT_MODE_MAGIC
    mov [multiboot_info_pointer], ebx

    ; GRUB enters in 32-bit protected mode with paging disabled. Install a
    ; private flat GDT before changing data segments or calling kernel code.
    lgdt [mb_gdt_descriptor]
    jmp 0x08:.segments_ready
.segments_ready:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; GRUB zeroes the BSS segment already; clear it here too so the kernel
    ; does not depend on that (it lives in its own segment at 0x10000).
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    ; A stack in the BSS until the boot data is out of the kernel's way.
    mov esp, boot_stack_top
    call mb_copy_info
    call mb_copy_memory_map
    call mb_find_image_module
    call mb_relocate_module
    mov esp, 0x00400000

    call require_sse2

    ; Match the CPU setup performed by the BIOS entry path.
    mov eax, cr0
    and eax, 0xFFFFFFFB
    or eax, 0x00000002
    mov cr0, eax
    mov eax, cr4
    or eax, (1 << 9) | (1 << 10)
    mov cr4, eax
    call kernel_main
.halt:
    cli
    hlt
    jmp .halt

mb_copy_memory_map:
    pushad
    mov dword [E820_COUNT_ADDR], 0
    mov esi, [multiboot_info_pointer]
    test esi, esi
    jz .done
    ; The table must not overwrite the information it is copied from.
    cmp esi, E820_MAP_ADDR + E820_LIMIT * 24
    jb .done
    mov eax, [esi]
    cmp eax, 16
    jb .done
    add eax, esi
    jc .done
    mov edx, eax                    ; end of Multiboot2 information
    add esi, 8
.tag_loop:
    cmp esi, edx
    jae .done
    mov eax, [esi + 4]
    cmp eax, 8
    jb .done
    mov ecx, esi
    add ecx, eax
    jc .done
    cmp ecx, edx
    ja .done
    cmp dword [esi], 0
    je .done
    cmp dword [esi], 6              ; memory-map tag
    jne .next_tag
    cmp eax, 16
    jb .next_tag
    mov ebp, [esi + 8]              ; entry size
    cmp ebp, 24
    jb .next_tag
    lea edi, [esi + 16]
    mov ebx, ecx                    ; end of this tag
.entry_loop:
    mov eax, edi
    add eax, ebp
    jc .map_done
    cmp eax, ebx
    ja .map_done
    cmp dword [E820_COUNT_ADDR], E820_LIMIT
    jae .map_done
    mov eax, [E820_COUNT_ADDR]
    imul eax, eax, 24
    add eax, E820_MAP_ADDR
    mov ecx, [edi]
    mov [eax], ecx
    mov ecx, [edi + 4]
    mov [eax + 4], ecx
    mov ecx, [edi + 8]
    mov [eax + 8], ecx
    mov ecx, [edi + 12]
    mov [eax + 12], ecx
    mov ecx, [edi + 16]
    mov [eax + 16], ecx
    mov dword [eax + 20], 1        ; Multiboot entries are enabled.
    inc dword [E820_COUNT_ADDR]
    add edi, ebp
    jmp .entry_loop
.map_done:
    mov esi, ebx
    add esi, 7
    and esi, 0xFFFFFFF8
    jmp .tag_loop
.next_tag:
    mov esi, ecx
    add esi, 7
    and esi, 0xFFFFFFF8
    jmp .tag_loop
.done:
    popad
    ret

mb_find_image_module:
    pushad
    mov dword [MULTIBOOT_INFO_ADDR], 0
    mov dword [MULTIBOOT_INFO_ADDR + 4], 0
    mov dword [MULTIBOOT_INFO_ADDR + 8], 0
    mov esi, [multiboot_info_pointer]
    test esi, esi
    jz .done
    mov eax, [esi]
    add eax, esi
    jc .done
    mov edx, eax
    add esi, 8
.tag_loop:
    cmp esi, edx
    jae .done
    mov eax, [esi + 4]
    cmp eax, 8
    jb .done
    mov ecx, esi
    add ecx, eax
    jc .done
    cmp ecx, edx
    ja .done
    cmp dword [esi], 0
    je .done
    cmp dword [esi], 3              ; Multiboot module tag
    jne .next_tag
    cmp eax, 16
    jb .next_tag
    mov eax, [esi + 8]               ; module start
    mov ebx, [esi + 12]              ; module end
    cmp ebx, eax
    jbe .next_tag
    mov dword [MULTIBOOT_INFO_ADDR], MULTIBOOT_DISK_MAGIC
    mov [MULTIBOOT_INFO_ADDR + 4], eax
    sub ebx, eax
    mov [MULTIBOOT_INFO_ADDR + 8], ebx
    jmp .done
.next_tag:
    mov esi, ecx
    add esi, 7
    and esi, 0xFFFFFFF8
    jmp .tag_loop
.done:
    popad
    ret

; ---------------------------------------------------------------------------
; Keeps a copy of the Multiboot2 information in the BSS (the kernel reads its
; framebuffer tag after the heap is in use).
; ---------------------------------------------------------------------------
mb_copy_info:
    pushad
    mov esi, [multiboot_info_pointer]
    test esi, esi
    jz .done
    mov ecx, [esi]
    cmp ecx, MB_INFO_COPY_SIZE
    ja .done
    mov edi, mb_info_copy
    rep movsb
    mov dword [multiboot_info_pointer], mb_info_copy
.done:
    popad
    ret

; ---------------------------------------------------------------------------
; Moves the live disk image module to LIVE_RAMDISK_BASE (where ext2 copies it
; anyway) when it overlaps the kernel's stack or heap.
; ---------------------------------------------------------------------------
mb_relocate_module:
    pushad
    cmp dword [MULTIBOOT_INFO_ADDR], MULTIBOOT_DISK_MAGIC
    jne .done
    mov esi, [MULTIBOOT_INFO_ADDR + 4]  ; start
    mov ecx, [MULTIBOOT_INFO_ADDR + 8]  ; bytes
    mov eax, esi
    add eax, ecx                        ; end
    jc .done
    cmp esi, KERNEL_HEAP_END
    jae .done                           ; above the heap
    cmp eax, KERNEL_STACK_BOTTOM
    jbe .done                           ; below the stack
    mov edx, LIVE_RAMDISK_BASE
    add edx, ecx                        ; end of the destination
    jc .done
    call mb_ramdisk_usable
    jc .done                            ; nowhere to go: ext2 reports it
    ; The source starts below the destination: copy from the end down, as
    ; the two may overlap.
    lea esi, [esi + ecx - 1]
    mov edi, LIVE_RAMDISK_BASE
    lea edi, [edi + ecx - 1]
    std
    rep movsb
    cld
    mov dword [MULTIBOOT_INFO_ADDR + 4], LIVE_RAMDISK_BASE
.done:
    popad
    ret

; CF clear when [LIVE_RAMDISK_BASE, EDX) lies in one usable memory map entry.
mb_ramdisk_usable:
    push eax
    push ecx
    push esi
    mov ecx, [E820_COUNT_ADDR]
    mov esi, E820_MAP_ADDR
.next:
    test ecx, ecx
    jz .no
    cmp dword [esi + 16], 1             ; usable RAM
    jne .skip
    cmp dword [esi + 4], 0              ; starts above 4 GiB
    jne .skip
    mov eax, [esi]
    cmp eax, LIVE_RAMDISK_BASE
    ja .skip
    cmp dword [esi + 12], 0
    jne .yes                            ; 4 GiB or longer
    add eax, [esi + 8]
    jc .yes
    cmp eax, edx
    jae .yes
.skip:
    add esi, 24
    dec ecx
    jmp .next
.no:
    stc
    jmp .ret
.yes:
    clc
.ret:
    pop esi
    pop ecx
    pop eax
    ret

align 8
mb_gdt:
    dq 0
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF
mb_gdt_end:
mb_gdt_descriptor:
    dw mb_gdt_end - mb_gdt - 1
    dd mb_gdt

global multiboot_info_pointer
multiboot_info_pointer: dd 0

; ---------------------------------------------------------------------------
; CykOS requires SSE2 (user programs are built for it). Stop with a message on
; older CPUs instead of faulting later. Clobbers eax, ebx, ecx, edx, esi, edi.
; ---------------------------------------------------------------------------
require_sse2:
    pushfd                      ; CPUID present? (EFLAGS.ID is writable)
    pop eax
    mov ecx, eax
    xor eax, 1 << 21
    push eax
    popfd
    pushfd
    pop eax
    push ecx
    popfd
    xor eax, ecx
    test eax, 1 << 21
    jz .unsupported
    xor eax, eax
    cpuid
    cmp eax, 1
    jb .unsupported
    mov eax, 1
    cpuid
    and edx, (1 << 24) | (1 << 25) | (1 << 26) ; FXSR, SSE, SSE2
    cmp edx, (1 << 24) | (1 << 25) | (1 << 26)
    jne .unsupported
    ret
.unsupported:
    mov esi, .message
    mov edi, 0xB8000
.print:
    lodsb
    test al, al
    jz .stop
    mov ah, 0x4F                ; white on red
    stosw
    jmp .print
.stop:
    cli
    hlt
    jmp .stop
.message:
    db "CykOS requires a CPU with SSE2 (Pentium 4 / Athlon 64 or newer). System halted.", 0

section .bss
alignb 16
mb_info_copy: resb MB_INFO_COPY_SIZE
boot_stack: resb 4096
boot_stack_top:
