/* CykOS High-Address ELF32-i386 Linker Script
 * Places large static executables (GCC, cc1, as, ld, etc.) at 64 MiB (0x04000000),
 * allowing large process heaps and mmap allocations below the reserved stack
 * at 0x5F000000. The kernel maps user memory below 0x60000000.
 */
OUTPUT_FORMAT("elf32-i386")
OUTPUT_ARCH(i386)
ENTRY(_start)

SECTIONS
{
    . = 0x04000000;

    .text ALIGN(4096) : {
        *(.entry)
        *(.text .text.*)
    }

    .rodata ALIGN(4096) : {
        *(.rodata .rodata.*)
    }

    .data ALIGN(4096) : {
        __preinit_array_start = .;
        KEEP(*(.preinit_array))
        __preinit_array_end = .;
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
        __fini_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        __fini_array_end = .;
        __ctors_start = .;
        KEEP(*(.ctors))
        __ctors_end = .;
        __dtors_start = .;
        KEEP(*(.dtors))
        __dtors_end = .;
        *(.data .data.*)
        *(.got .got.* .got.plt)
    }

    .bss ALIGN(4096) : {
        *(COMMON)
        *(.bss .bss.*)
    }

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}
