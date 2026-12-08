/* CykOS libc heap allocator (malloc, free, calloc, realloc) on top of sbrk.
 *
 * Every block starts with a header and the blocks form a list in address
 * order, so neighbours can be merged in constant time. Free blocks are also
 * kept in segregated lists, one per power-of-two size class, with a bitmap of
 * the non-empty classes: a request looks only at free blocks of a suitable
 * size instead of walking the whole heap. Oversized blocks are split, and the
 * last block grows in place when the heap has to expand.
 *
 * Programs may call sbrk() themselves, so blocks are merged only when they
 * are physically adjacent. The allocator is not thread-safe (CykOS processes
 * are single-threaded). */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct block {
    size_t size;            /* payload bytes, a multiple of ALIGNMENT */
    unsigned int is_free;
    struct block* next;     /* next block in address order */
    struct block* prev;     /* previous block in address order */
} block_t;

/* A free block stores its size-class links in its payload. */
typedef struct {
    block_t* next_free;
    block_t* prev_free;
} free_links_t;

/* 16 as on i386 glibc: max_align_t and C++ operator new assume it. The
 * 16-byte header keeps payloads aligned. */
#define ALIGNMENT    16u
#define HEADER       ((size_t)sizeof(block_t))
#define MIN_PAYLOAD  ((size_t)sizeof(free_links_t))
#define MIN_SPLIT    (HEADER + 32u)      /* smallest remainder worth splitting off */
#define MIN_GROWTH   (64u * 1024u)       /* sbrk granularity */
#define SIZE_MAX_REQ (0x7FFFFFFFu - HEADER - MIN_GROWTH)
#define CLASS_COUNT  32u

static block_t* g_first;
static block_t* g_last;
static block_t* g_classes[CLASS_COUNT];
static unsigned int g_class_bits;

static inline free_links_t* links(block_t* b) { return (free_links_t*)(b + 1); }
static inline unsigned char* payload_end(const block_t* b) {
    return (unsigned char*)(b + 1) + b->size;
}
static inline int adjacent(const block_t* a, const block_t* b) {
    return a && b && payload_end(a) == (const unsigned char*)b;
}

static unsigned int size_class(size_t size) {
    unsigned int c = 31u - (unsigned int)__builtin_clz((unsigned int)size);
    return c < CLASS_COUNT ? c : CLASS_COUNT - 1u;
}

static void class_insert(block_t* b) {
    unsigned int c = size_class(b->size);
    free_links_t* l = links(b);
    l->prev_free = NULL;
    l->next_free = g_classes[c];
    if (g_classes[c]) links(g_classes[c])->prev_free = b;
    g_classes[c] = b;
    g_class_bits |= 1u << c;
    b->is_free = 1;
}

static void class_remove(block_t* b) {
    unsigned int c = size_class(b->size);
    free_links_t* l = links(b);
    if (l->prev_free) links(l->prev_free)->next_free = l->next_free;
    else g_classes[c] = l->next_free;
    if (l->next_free) links(l->next_free)->prev_free = l->prev_free;
    if (!g_classes[c]) g_class_bits &= ~(1u << c);
    b->is_free = 0;
}

/* Smallest-class-first search; within a class the first block that fits. */
static block_t* find_fit(size_t size) {
    unsigned int c = size_class(size);
    for (block_t* b = g_classes[c]; b; b = links(b)->next_free) {
        if (b->size >= size) return b;
    }
    unsigned int higher = c + 1u < CLASS_COUNT ? g_class_bits & ~((2u << c) - 1u) : 0;
    if (!higher) return NULL;
    /* Every block in a higher class is at least 2^(c+1) > size. */
    return g_classes[__builtin_ctz(higher)];
}

/* Unlinks b from the address list (b has been merged into its predecessor). */
static void list_unlink(block_t* b) {
    if (b->prev) b->prev->next = b->next;
    else g_first = b->next;
    if (b->next) b->next->prev = b->prev;
    else g_last = b->prev;
}

/* Marks b free, merges it with free neighbours and files the result. */
static void release(block_t* b) {
    block_t* next = b->next;
    if (next && next->is_free && adjacent(b, next)) {
        class_remove(next);
        b->size += HEADER + next->size;
        list_unlink(next);
    }
    block_t* prev = b->prev;
    if (prev && prev->is_free && adjacent(prev, b)) {
        class_remove(prev);
        prev->size += HEADER + b->size;
        list_unlink(b);
        b = prev;
    }
    class_insert(b);
}

/* Cuts an allocated block down to `size`, freeing the rest if worthwhile. */
static void trim(block_t* b, size_t size) {
    if (b->size < size + MIN_SPLIT) return;
    block_t* rest = (block_t*)((unsigned char*)(b + 1) + size);
    rest->size = b->size - size - HEADER;
    rest->is_free = 0;
    rest->prev = b;
    rest->next = b->next;
    if (b->next) b->next->prev = rest;
    else g_last = rest;
    b->next = rest;
    b->size = size;
    release(rest);
}

static size_t request_size(size_t size) {
    if (size > SIZE_MAX_REQ) return 0;
    if (size < MIN_PAYLOAD) size = MIN_PAYLOAD;
    return (size + ALIGNMENT - 1u) & ~(size_t)(ALIGNMENT - 1u);
}

static size_t growth_for(size_t needed) {
    size_t growth = needed < MIN_GROWTH ? MIN_GROWTH : needed;
    return (growth + 4095u) & ~(size_t)4095u;
}

/* Extends the heap so that a block of `size` payload bytes exists at its end;
 * returns that block, allocated. */
static block_t* grow_heap(size_t size) {
    unsigned char* brk_now = (unsigned char*)sbrk(0);
    if (brk_now == (unsigned char*)-1) return NULL;

    block_t* last = g_last;
    if (last && last->is_free && payload_end(last) == brk_now) {
        /* Extend the free tail block in place. */
        size_t growth = growth_for(size - last->size);
        if (sbrk((intptr_t)growth) == (void*)-1) {
            growth = size - last->size;   /* retry without the slack */
            if (sbrk((intptr_t)growth) == (void*)-1) return NULL;
        }
        class_remove(last);
        last->size += growth;
        return last;
    }

    size_t pad = (size_t)(-(uintptr_t)brk_now) & (ALIGNMENT - 1u);
    size_t growth = growth_for(pad + HEADER + size);
    unsigned char* base = (unsigned char*)sbrk((intptr_t)growth);
    if (base == (unsigned char*)-1) {
        growth = pad + HEADER + size;
        base = (unsigned char*)sbrk((intptr_t)growth);
        if (base == (unsigned char*)-1) return NULL;
    }
    block_t* b = (block_t*)(base + pad);
    b->size = (growth - pad - HEADER) & ~(size_t)(ALIGNMENT - 1u);
    b->is_free = 0;
    b->next = NULL;
    b->prev = g_last;
    if (g_last) g_last->next = b;
    else g_first = b;
    g_last = b;
    return b;
}

static void* do_malloc(size_t size) {
    /* malloc(0) returns a unique pointer, as glibc and musl do: code that
     * treats NULL as failure (calloc(1, sizeof empty_struct)) relies on it. */
    if (size == 0) size = 1;
    size = request_size(size);
    if (!size) return NULL;

    block_t* b = find_fit(size);
    if (b) class_remove(b);
    else if (!(b = grow_heap(size))) return NULL;
    trim(b, size);
    return b + 1;
}

static void do_free(void* ptr) {
    if (!ptr) return;
    block_t* b = (block_t*)ptr - 1;
    if (b->is_free) return; /* double free: ignore */
    release(b);
}

static void* do_realloc(void* ptr, size_t size) {
    if (!ptr) return do_malloc(size);
    if (size == 0) {
        do_free(ptr);
        return NULL;
    }
    size_t needed = request_size(size);
    if (!needed) return NULL;

    block_t* b = (block_t*)ptr - 1;
    if (b->size >= needed) {
        trim(b, needed);
        return ptr;
    }

    /* Absorb a free successor. */
    block_t* next = b->next;
    if (next && next->is_free && adjacent(b, next) &&
        b->size + HEADER + next->size >= needed) {
        class_remove(next);
        b->size += HEADER + next->size;
        list_unlink(next);
        trim(b, needed);
        return ptr;
    }

    /* The last block can grow with the heap. */
    if (b == g_last && payload_end(b) == (unsigned char*)sbrk(0)) {
        size_t growth = growth_for(needed - b->size);
        if (sbrk((intptr_t)growth) != (void*)-1 ||
            sbrk((intptr_t)(growth = needed - b->size)) != (void*)-1) {
            b->size += growth;
            trim(b, needed);
            return ptr;
        }
    }

    void* moved = do_malloc(size);
    if (!moved) return NULL;
    memcpy(moved, ptr, b->size);
    do_free(ptr);
    return moved;
}

/* GNU extension: the usable size of an allocated block, at least the size
 * that was requested; 0 for NULL. */
size_t malloc_usable_size(void* ptr) {
    if (!ptr) return 0;
    return ((block_t*)ptr - 1)->size;
}

/* Memory aligned to `alignment` (a power of two): over-allocate, then split
 * the block so the payload starts at an aligned address and release the
 * leading part. */
static void* do_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1u))) {
        errno = EINVAL;
        return NULL;
    }
    if (alignment <= ALIGNMENT) return do_malloc(size);
    size_t needed = request_size(size ? size : 1);
    if (!needed || needed > SIZE_MAX_REQ - alignment - HEADER - MIN_SPLIT) {
        errno = ENOMEM;
        return NULL;
    }
    unsigned char* raw = do_malloc(needed + alignment + HEADER + MIN_SPLIT);
    if (!raw) return NULL;
    block_t* b = (block_t*)raw - 1;
    uintptr_t p = ((uintptr_t)raw + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    if (p != (uintptr_t)raw) {
        /* The leading part must hold a header and a minimal payload. */
        while (p - (uintptr_t)raw < HEADER + MIN_PAYLOAD) p += alignment;
        block_t* aligned = (block_t*)p - 1;
        aligned->size = b->size - (p - (uintptr_t)raw);
        aligned->is_free = 0;
        aligned->prev = b;
        aligned->next = b->next;
        if (b->next) b->next->prev = aligned;
        else g_last = aligned;
        b->next = aligned;
        b->size = (size_t)((unsigned char*)aligned - raw);
        release(b);
        b = aligned;
    }
    trim(b, needed);
    return b + 1;
}

/* ---- public entry points: one lock serialises the heap between threads ---- */

void __cykos_lock(volatile int* lock);
void __cykos_unlock(volatile int* lock);
static volatile int g_heap_lock;

/* fork(): hold the heap across it; the child (one thread) starts unlocked. */
void __malloc_fork(int phase) {
    if (phase == 0) __cykos_lock(&g_heap_lock);
    else if (phase == 1) __cykos_unlock(&g_heap_lock);
    else g_heap_lock = 0;
}

void* malloc(size_t size) {
    __cykos_lock(&g_heap_lock);
    void* p = do_malloc(size);
    __cykos_unlock(&g_heap_lock);
    return p;
}

void free(void* ptr) {
    if (!ptr) return;
    __cykos_lock(&g_heap_lock);
    do_free(ptr);
    __cykos_unlock(&g_heap_lock);
}

void* calloc(size_t nmemb, size_t size) {
    if (nmemb && size > (size_t)-1 / nmemb) return NULL;
    size_t total = nmemb * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t size) {
    __cykos_lock(&g_heap_lock);
    void* p = do_realloc(ptr, size);
    __cykos_unlock(&g_heap_lock);
    return p;
}

void* aligned_alloc(size_t alignment, size_t size) {
    __cykos_lock(&g_heap_lock);
    void* p = do_aligned_alloc(alignment, size);
    __cykos_unlock(&g_heap_lock);
    return p;
}

int posix_memalign(void** memptr, size_t alignment, size_t size) {
    if (alignment < sizeof(void*) || (alignment & (alignment - 1u))) return EINVAL;
    int saved = errno;
    void* p = aligned_alloc(alignment, size);
    if (!p) {
        int err = errno == EINVAL ? EINVAL : ENOMEM;
        errno = saved;
        return err;
    }
    *memptr = p;
    return 0;
}

void* memalign(size_t alignment, size_t size) {
    return aligned_alloc(alignment, size);
}

void* valloc(size_t size) {
    return aligned_alloc(4096u, size);
}
