#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator: singly-linked first-fit free list + boundary tags.
 *
 * Block layout (every block is 8-byte aligned; all sizes are multiples of 8):
 *   offset +0            : 8 bytes, usable_bytes | FREE_BIT        (header)
 *   offset +8            : 8 bytes  - free block: next free-list node
 *                                   - allocated block: requested size (realloc)
 *   offset +16           : 8 bytes, stash: base address of this block
 *   offset +24           : usable_bytes of user data
 *   offset +24+usable    : 8 bytes, copy of header (footer / boundary tag)
 * Total block size: usable + 32.
 *
 * malloc returns block+24 (8-byte aligned).  aligned_alloc places the user
 * pointer at the first `alignment`-aligned address >= block+24 and stores the
 * block base in the stash word immediately before the returned pointer, so
 * free()/realloc() can always recover the block uniformly.
 *
 * All bookkeeping lives inside the pool plus three fixed statics; the system
 * allocator is never used.
 */

static uintptr_t g_base;
static uintptr_t g_end;
static void *g_head; /* free-list head (singly linked through offset +8) */

#define FREE_BIT 1ULL
#define MIN_BLOCK 40ULL /* 32 bytes of overhead + 8 usable bytes */

static uint64_t load64(const void *p) {
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void store64(void *p, uint64_t v) { memcpy(p, &v, sizeof v); }

void allocator_init(void *pool, size_t pool_bytes) {
    g_head = NULL;
    uintptr_t p = (uintptr_t)pool;
    uintptr_t base = (p + 7) & ~(uintptr_t)7; /* 8-byte align the pool */
    uintptr_t avail = (pool_bytes > SIZE_MAX - base)
                          ? (SIZE_MAX - base)
                          : (uintptr_t)pool_bytes;
    g_base = base;
    g_end = base + avail;
    if (avail < MIN_BLOCK) return;
    size_t usable = (size_t)((avail - 32) & ~(uintptr_t)7);
    store64((void *)base, usable | FREE_BIT);
    store64((void *)(base + 8), 0);
    store64((void *)(base + 24 + usable), usable | FREE_BIT);
    g_head = (void *)base;
}

static void list_unlink(void *blk) {
    void *cur = g_head;
    void **slot = &g_head;
    while (cur != NULL) {
        if (cur == blk) {
            *slot = (void *)load64((char *)blk + 8);
            return;
        }
        slot = (void **)((char *)cur + 8);
        cur = *slot;
    }
}

/* Split `needed` bytes off the free block at blk, mark the rest allocated,
 * and return a free tail block (if the remainder is big enough). */
static void carve(uintptr_t blk, size_t usable, size_t needed, size_t req) {
    if (usable - needed >= MIN_BLOCK) {
        size_t tail = usable - needed - 32;
        uintptr_t nxt = blk + 32 + needed;
        store64((void *)nxt, tail | FREE_BIT);
        store64((void *)(nxt + 24 + tail), tail | FREE_BIT);
        store64((void *)(nxt + 8), (uint64_t)(uintptr_t)g_head);
        g_head = (void *)nxt;
        usable = needed;
    }
    store64((void *)blk, usable);                 /* header: free bit clear */
    store64((void *)(blk + 24 + usable), usable); /* footer */
    store64((void *)(blk + 8), (uint64_t)req);    /* requested size */
}

void *allocator_malloc(size_t size) {
    if (size == 0 || size > SIZE_MAX - 7) return NULL;
    size_t needed = (size + 7) & ~(size_t)7;

    void *cur = g_head;
    void **slot = &g_head;
    while (cur != NULL) {
        uintptr_t blk = (uintptr_t)cur;
        size_t usable = (size_t)(load64((void *)blk) & ~FREE_BIT);
        if (usable >= needed) {
            *slot = (void *)load64((char *)blk + 8);
            carve(blk, usable, needed, size);
            void *ptr = (void *)(blk + 24);
            store64((char *)ptr - 8, (uint64_t)blk);
            return ptr;
        }
        slot = (void **)((char *)blk + 8);
        cur = *slot;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0) return NULL;
    if ((alignment % sizeof(void *)) != 0) return NULL;
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (size == 0 || size > SIZE_MAX - 7) return NULL;
    if (alignment > SIZE_MAX - g_end) return NULL;
    if (size > SIZE_MAX - alignment) return NULL;

    size_t s8 = (size + 7) & ~(size_t)7;

    void *cur = g_head;
    void **slot = &g_head;
    while (cur != NULL) {
        uintptr_t blk = (uintptr_t)cur;
        size_t usable = (size_t)(load64((void *)blk) & ~FREE_BIT);
        uintptr_t ptr = (blk + 24 + (uintptr_t)alignment - 1) &
                        ~((uintptr_t)alignment - 1);
        size_t slack = (size_t)(ptr - (blk + 24));
        size_t needed = slack + s8;
        if (usable >= needed) {
            *slot = (void *)load64((char *)blk + 8);
            carve(blk, usable, needed, size);
            store64((char *)ptr - 8, (uint64_t)blk);
            return (void *)ptr;
        }
        slot = (void **)((char *)blk + 8);
        cur = *slot;
    }
    return NULL;
}

/* Recover the base of the block owning ptr (a pointer previously returned by
 * malloc/aligned_alloc).  Returns 0 when ptr does not look like a live
 * allocation, so freeing arbitrary pointers is a harmless no-op. */
static uintptr_t find_block(void *ptr) {
    if (g_end < g_base + MIN_BLOCK) return 0;
    uintptr_t p = (uintptr_t)ptr;
    if ((p & 7) != 0) return 0;
    if (p < g_base + 24 || p > g_end) return 0;
    uintptr_t blk = (uintptr_t)load64((void *)(p - 8));
    if (blk < g_base || blk >= g_end || (blk & 7) != 0) return 0;
    uint64_t w0 = load64((void *)blk);
    if (w0 & FREE_BIT) return 0;
    size_t usable = (size_t)(w0 & ~FREE_BIT);
    if (usable < 8 || (usable & 7) != 0) return 0;
    if (blk + 24 > p) return 0;
    if (p - (blk + 24) > usable) return 0;
    if (blk + 32 + usable > g_end) return 0;
    if (load64((void *)(blk + 24 + usable)) != w0) return 0;
    return blk;
}

void allocator_free(void *ptr) {
    if (ptr == NULL) return;
    uintptr_t blk = find_block(ptr);
    if (blk == 0) return;

    size_t usable = (size_t)(load64((void *)blk) & ~FREE_BIT);
    uintptr_t start = blk;
    uintptr_t end = blk + 32 + usable;

    /* Coalesce with the previous block (via its footer / boundary tag). */
    if (blk > g_base) {
        uint64_t pf = load64((void *)(blk - 8));
        if (pf & FREE_BIT) {
            size_t ps = (size_t)(pf & ~FREE_BIT);
            uintptr_t pb = blk - 32 - ps;
            if (pb >= g_base && pb < blk && load64((void *)pb) == pf) {
                list_unlink((void *)pb);
                start = pb;
            }
        }
    }

    /* Coalesce with the next block. */
    if (end + 32 <= g_end) {
        uint64_t nw = load64((void *)end);
        if (nw & FREE_BIT) {
            size_t ns = (size_t)(nw & ~FREE_BIT);
            if (end + 32 + ns <= g_end &&
                load64((void *)(end + 24 + ns)) == nw) {
                list_unlink((void *)end);
                end += 32 + ns;
            }
        }
    }

    size_t merged = (size_t)(end - start - 32);
    store64((void *)start, merged | FREE_BIT);
    store64((void *)(end - 8), merged | FREE_BIT);
    store64((void *)(start + 8), (uint64_t)(uintptr_t)g_head);
    g_head = (void *)start;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    uintptr_t blk = find_block(ptr);
    if (blk == 0) return NULL;

    size_t usable = (size_t)(load64((void *)blk) & ~FREE_BIT);
    size_t old = (size_t)load64((void *)(blk + 8));
    size_t needed = (new_size > SIZE_MAX - 7) ? SIZE_MAX
                                              : ((new_size + 7) & ~(size_t)7);

    if (needed <= usable) { /* grow or shrink in place */
        store64((void *)(blk + 8), (uint64_t)new_size);
        return ptr;
    }

    /* Try to move to a fresh block. */
    void *np = allocator_malloc(new_size);
    if (np != NULL) {
        size_t keep = old < new_size ? old : new_size;
        memcpy(np, ptr, keep);
        allocator_free(ptr);
        return np;
    }

    /* Last resort: expand into a free right neighbor. */
    uintptr_t end = blk + 32 + usable;
    if (end + 32 <= g_end) {
        uint64_t nw = load64((void *)end);
        if (nw & FREE_BIT) {
            size_t ns = (size_t)(nw & ~FREE_BIT);
            if (end + 32 + ns <= g_end &&
                load64((void *)(end + 24 + ns)) == nw) {
                size_t merged = usable + 32 + ns;
                if (merged >= needed) {
                    list_unlink((void *)end);
                    store64((void *)blk, merged);                 /* allocated */
                    store64((void *)(blk + 24 + merged), merged); /* footer */
                    store64((void *)(blk + 8), (uint64_t)new_size);
                    return ptr;
                }
            }
        }
    }
    return NULL;
}
