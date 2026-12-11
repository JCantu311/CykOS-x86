/* CykOS High-Address ELF32-i386 Linker Script
 * Places large static executables (GCC, cc1, as, ld, etc.) at 64 MiB (0x04000000),
 * allowing large process heaps and mmap allocations below the reserved stack
 * at 0x5F000000. The kernel maps user memory below 0x60000000.
 */
OUTPUT_FORMAT("elf32-i386")
OUTPUT_ARCH(i386)
ENTRY(_start)

/* Code and read-only data load read/execute, everything after them
 * read/write; the TLS template is also described by its own header, and so
 * is the dynamic section of a program linked against shared libraries
 * (-specs=cykos-dynamic.specs); in a static program PT_DYNAMIC is empty. */
PHDRS
{
    text    PT_LOAD FILEHDR PHDRS FLAGS(5);   /* headers mapped: __ehdr_start */
    data    PT_LOAD FLAGS(6);
    tls     PT_TLS FLAGS(4);
    dynamic PT_DYNAMIC FLAGS(6);
    stack   PT_GNU_STACK FLAGS(6);
}

SECTIONS
{
    . = 0x04000000 + SIZEOF_HEADERS;

    .text ALIGN(4096) : {
        *(.entry)
        *(.text .text.*)
    } :text

    /* What the kernel needs to link a program against shared libraries:
     * its symbols, their hash table and its relocations. */
    .hash : { *(.hash) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .rel.dyn : { *(.rel.dyn .rel.got .rel.bss .rel.data .rel.data.*) }
    .rel.plt : { *(.rel.plt) }
    .plt : { *(.plt .plt.*) }

    .rodata ALIGN(4096) : {
        *(.rodata .rodata.*)
    }

    /* C++ exception handling: crtbegin.o registers this section's frame
     * descriptions with the libgcc unwinder and crtend.o terminates it.
     * Programs without crtbegin.o just carry their unwind tables. */
    .eh_frame : {
        KEEP(*(.eh_frame))
        *(.eh_frame.*)
    }
    .gcc_except_table : {
        *(.gcc_except_table .gcc_except_table.*)
    }

    /* Thread-local storage template (the PT_TLS segment): .tdata holds
     * initial values, .tbss the zero-filled rest. The kernel copies it for
     * the first thread and libc for each new one. It opens the writable
     * segment, and .data first skips .tbss's size, so the whole template
     * lies inside a loaded segment. -fdata-sections objects (libstdc++)
     * use the .tdata.* / .tbss.* names. */
    . = ALIGN(4096);   /* the writable segment starts on its own page */
    .tdata : {
        *(.tdata .tdata.* .gnu.linkonce.td.*)
    } :data :tls
    .tbss : {
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)
    } :data :tls

    .data : {
        . += SIZEOF(.tbss);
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
    } :data
    .dynamic : { *(.dynamic) } :data :dynamic

    .bss ALIGN(4096) : {
        *(COMMON)
        *(.bss .bss.*)
        *(.dynbss)
    } :data

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.interp)
    }
}
