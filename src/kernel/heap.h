#ifndef HEAP_H
#define HEAP_H

#include "cykastd.h"

// Kernel heap stays below 8 MiB; app heap pages begin at 8 MiB and are mapped
// user-accessible only up to the contiguous RAM end reported by E820.
#define HEAP_START_ADDR       0x400000
#define HEAP_MAX_ADDR         0x800000 // Keep app memory separate from kernel allocator metadata.
#define HEAP_FALLBACK_MAX_ADDR 0x800000 // Safe ceiling if E820 is unavailable

void  heap_init(void);
void* sbrk(int increment);
void* malloc(size_t size);
void  free(void* ptr);
void* realloc(void* ptr, size_t size);
void* calloc(size_t num, size_t size);
void  heap_set_allocation_owner(unsigned int owner);
/* Allocations are tagged with the running program and freed when it exits;
 * long-lived kernel state must be allocated with owner 0. */
unsigned int heap_get_allocation_owner(void);
void  heap_free_allocations_by_owner(unsigned int owner);

// Diagnostics
size_t heap_get_used_bytes(void);
size_t heap_get_free_bytes(void);
unsigned int heap_get_max_addr(void);
unsigned int heap_get_usable_memory_end(void);
/* Allocations that belong to the kernel rather than the running app: they are
 * not freed when the app exits (heap_free_allocations_by_owner). Use them for
 * anything that can outlive the call that created it - page tables, task
 * stacks, objects shared between processes, lazily created buffers. */
void* kmalloc(size_t size);
void* kcalloc(size_t count, size_t size);

#endif // HEAP_H
