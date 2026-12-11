#ifndef CYKOS_PAGING_H
#define CYKOS_PAGING_H

typedef struct paging_space paging_space_t;

/* PAE paging. Every address space identity-maps the low 32 MiB; user space
 * runs to 0xC0000000; the kernel reaches physical 0-768 MiB through a window
 * at 0xC0000000 and device registers through paging_ioremap. */
int paging_init(void);
/* Maps device memory (anywhere the CPU can address) uncached - write-combining inside the
 * paging_set_write_combining range - and returns its kernel address, or 0. */
void* paging_ioremap(unsigned long long physical, unsigned int length);
/* Kernel address of physical RAM in the low 768 MiB, or 0 when the range
 * lies beyond it. */
void* paging_lowmem_pointer(unsigned int physical, unsigned int length);
/* memmove between physical addresses below 4 GiB. */
int paging_copy_physical(unsigned int destination, unsigned int source, unsigned int length);
/* Keep the page allocator away from physical memory in use (live RAM disk),
 * or give it back. Release frees only frames the memory map calls usable. */
void paging_reserve_physical(unsigned int start, unsigned int length);
void paging_release_physical(unsigned int start, unsigned int length);

/* Make an identity-mapped range accessible from CPL3 (must be below 32 MiB). */
int paging_set_user_range(unsigned int address, unsigned int length, int user);
int paging_user_range_valid(unsigned int address, unsigned int length);
/* Like paging_user_range_valid, and every page is writable. */
int paging_user_range_writable(unsigned int address, unsigned int length);

/* Per-process virtual address spaces. */
paging_space_t* paging_create_address_space(void);
paging_space_t* paging_clone_address_space(paging_space_t* src);
paging_space_t* paging_get_active_address_space(void);
void paging_destroy_address_space(paging_space_t* space);
void paging_switch_address_space(paging_space_t* space);
int paging_alloc_user_range(paging_space_t* space, unsigned int address, unsigned int length);
int paging_free_user_range(paging_space_t* space, unsigned int address, unsigned int length);
int paging_protect_user_range(paging_space_t* space, unsigned int address,
                              unsigned int length, int readable, int writable, int executable);
int paging_zero_user_range(paging_space_t* space, unsigned int address, unsigned int length);
void paging_memory_pages(unsigned int* total, unsigned int* free_pages);
int paging_user_range_mapped(paging_space_t* space, unsigned int address, unsigned int length);
/* Marks [physical, physical + length) - a framebuffer - for write-combining:
 * later kernel (paging_ioremap) and user (paging_map_user_device)
 * mappings of it use the PAT's WC type. Returns -1 when the CPU has no PAT
 * (the mappings then stay uncached). */
int paging_set_write_combining(unsigned int physical, unsigned int length);
/* Maps device memory (a framebuffer) at a user address above 32 MiB, uncached
 * (write-combining inside the paging_set_write_combining range).
 * Its frames are shared by fork and never returned to the page allocator. */
int paging_map_user_device(paging_space_t* space, unsigned int address,
                           unsigned int physical, unsigned int length);
/* Removes every user mapping of device memory in [physical, physical +
 * length) from every address space, forked copies included. */
void paging_revoke_device(unsigned int physical, unsigned int length);
/* Shared memory (shm.c): zeroed frames from the page allocator, the kernel
 * pointer to a frame, and user mappings of frames that fork shares and that
 * unmapping or destroying an address space does not free (shm.c is told
 * through its shm_space_* hooks). Addresses must be above 32 MiB. Frames are
 * physical addresses in the low 768 MiB. */
unsigned int paging_alloc_frame(void);
void paging_free_frame(unsigned int frame);
void* paging_frame_pointer(unsigned int frame);
/* Contiguous zeroed lowmem frames for kernel objects too big for the kernel
 * heap (the task table, kernel stacks): their kernel address, or 0. */
void* paging_alloc_kernel_pages(unsigned int count);
void paging_free_kernel_pages(void* pointer, unsigned int count);
int paging_map_user_frames(paging_space_t* space, unsigned int address,
                           const unsigned int* frames, unsigned int count, int writable);
/* The same for frames given by page number, which may lie anywhere in
 * physical memory (above 4 GiB with PAE): zeroed user frames for objects
 * that only processes read (the file cache). */
/* Whether the user page at `address` maps a shared (shm.c) frame. */
int paging_user_page_is_shared(paging_space_t* space, unsigned int address);
unsigned int paging_alloc_user_pfn(void);
void paging_free_pfn(unsigned int pfn);
int paging_map_user_pfns(paging_space_t* space, unsigned int address,
                         const unsigned int* pfns, unsigned int count, int writable);
/* True when every page of the range maps to the same physical address, so a
 * device may access it by DMA. */
int paging_is_identity_range(unsigned int address, unsigned int length);
/* First user-mapped page in the range, or 0 if none is mapped. */
unsigned int paging_first_user_page(paging_space_t* space, unsigned int address, unsigned int length);

#endif
