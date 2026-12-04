OUTPUT_FORMAT(elf32-i386)
ENTRY(multiboot_entry)
INCLUDE config/memory_layout.ld

__shell_image_base = SHELL_IMAGE_BASE;
__shell_image_limit = SHELL_IMAGE_END;

PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    /* GRUB's x86_64 UEFI build enters a Multiboot2 i386 kernel in 32-bit
       protected mode. Keep the image above low firmware memory. */
    . = 0x00100000;
    _kernel_start = .;

    .multiboot ALIGN(8) : { KEEP(*(.multiboot)) } :text
    .text : {
        KEEP(*(.text.uefi_entry))
        *(.text*)
        . = ALIGN(4);
        *(.rodata*)
        *(.rdata*)
        . = ALIGN(4);
        *(.data*)
        *(.data.rel.ro*)
        *(.data.rel.ro.local*)
        *(.got*)
        *(.got.plt*)
    } :text

    . = ALIGN(4);
    _kernel_end = .;

    /* BSS has its own load segment in 0x10000-0x90000, where the BIOS kernel
     * would sit; nothing else uses it on a UEFI boot. GRUB allocates and
     * zeroes each PT_LOAD segment separately, so it also keeps the
     * Multiboot2 information and modules out of this range. */
    . = 0x00010000;
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } :data

    /* _kernel_end is exclusive; equality leaves the fixed app region intact. */
    ASSERT(_kernel_end <= 0x00180000,
        "UEFI kernel overlaps the fixed user application image region")
    ASSERT(__bss_end <= 0x00090000,
        "UEFI kernel BSS overlaps the 0x90000 limit")

    /DISCARD/ : {
        *(.gcc_except_table*)
        *(.eh_frame*)
        *(.note*)
        *(.comment)
        *(.debug*)
    }
}
