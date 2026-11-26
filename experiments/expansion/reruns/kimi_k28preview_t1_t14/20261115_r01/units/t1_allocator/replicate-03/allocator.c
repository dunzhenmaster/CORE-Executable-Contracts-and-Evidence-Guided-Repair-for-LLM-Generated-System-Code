#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Simple sequential-fit allocator over a caller-provided pool.
 *
 * Layout: each block is [blk header | payload].  All headers and payloads
 * are kept 16-byte aligned so that allocator_aligned_alloc never needs an
 * interior header for alignments <= 16.  Free blocks are chained through
 * next_free.  On free, adjacent free blocks are coalesced by walking the
 * heap from the start (headers let us step block to block).
 */

typedef struct blk blk_t;
struct blk {
    size_t size;        /* payload bytes */
    blk_t *next_free;   /* valid only when free */
    int free;
};

#define BLK_HDR_SZ ((size_t)16) /* sizeof(blk_t) rounded up */
#define MIN_SPLIT  32           /* minimum payload to bother splitting */

static unsigned char *g_pool_start;
static unsigned char *g_pool_end;
static blk_t *g_free_head;
static int g_initialized;

static size_t align_up(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

static void coalesce(void) {
    unsigned char *p = g_pool_start;
    while (p + BLK_HDR_SZ <= g_pool_end) {
        blk_t *b = (blk_t *)p;
        size_t total = BLK_HDR_SZ + b->size;
        if (total == 0 || p + total > g_pool_end) break;
        if (b->free) {
            unsigned char *q = p + total;
            while (q + BLK_HDR_SZ <= g_pool_end) {
                blk_t *n = (blk_t *)q;
                size_t ntotal = BLK_HDR_SZ + n->size;
                if (ntotal == 0 || q + ntotal > g_pool_end) break;
                if (!n->free) break;
                b->size += ntotal;
                total += ntotal;
                q += ntotal;
            }
        }
        p += total;
    }
}

static void rebuild_free_list(void) {
    g_free_head = NULL;
    unsigned char *p = g_pool_start;
    while (p + BLK_HDR_SZ <= g_pool_end) {
        blk_t *b = (blk_t *)p;
        size_t total = BLK_HDR_SZ + b->size;
        if (total == 0 || p + total > g_pool_end) break;
        if (b->free) {
            b->next_free = g_free_head;
            g_free_head = b;
        }
        p += total;
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t raw = (uintptr_t)pool;
    uintptr_t start = align_up(raw, 16);
    g_pool_start = (unsigned char *)start;
    g_pool_end = (unsigned char *)raw + pool_bytes;
    g_free_head = NULL;
    g_initialized = 0;

    if (g_pool_end <= g_pool_start + BLK_HDR_SZ) return;

    blk_t *b = (blk_t *)g_pool_start;
    b->size = (size_t)(g_pool_end - g_pool_start) - BLK_HDR_SZ;
    b->size &= ~(size_t)15; /* keep payload multiple of 16 */
    b->free = 1;
    b->next_free = NULL;
    g_pool_end = g_pool_start + BLK_HDR_SZ + b->size;
    g_free_head = b;
    g_initialized = 1;
}

void *allocator_malloc(size_t size) {
    if (!g_initialized || size == 0) return NULL;
    size = align_up(size, 16);
    if (size < MIN_SPLIT / 2) size = 16;

    blk_t *prev = NULL;
    blk_t *b = g_free_head;
    while (b) {
        if (b->free && b->size >= size) {
            if (b->size >= size + BLK_HDR_SZ + MIN_SPLIT) {
                /* split: carve `size` off the front */
                blk_t *rest = (blk_t *)((unsigned char *)b + BLK_HDR_SZ + size);
                rest->size = b->size - size - BLK_HDR_SZ;
                rest->free = 1;
                rest->next_free = b->next_free;
                b->size = size;
                b->free = 0;
                if (prev) prev->next_free = rest; else g_free_head = rest;
            } else {
                b->free = 0;
                if (prev) prev->next_free = b->next_free; else g_free_head = b->next_free;
            }
            return (unsigned char *)b + BLK_HDR_SZ;
        }
        prev = b;
        b = b->next_free;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_initialized || size == 0) return NULL;
    if (alignment < 16) alignment = 16;
    if (alignment & (alignment - 1)) return NULL; /* not a power of two */

    /* Fast path: payload start is already 16-aligned, block is big enough. */
    size_t asize = align_up(size, 16);

    /* General path: allocate extra so we can split an aligned sub-block. */
    size_t extra = alignment + BLK_HDR_SZ + 16;
    if (asize > (size_t)-1 - extra) return NULL;

    /* Find a free block manually so we can control placement. */
    blk_t *prev = NULL;
    blk_t *b = g_free_head;
    while (b) {
        if (b->free && b->size >= asize + extra) break;
        prev = b;
        b = b->next_free;
    }
    if (!b) {
        /* Small alignments: every payload is already aligned, plain malloc
         * is enough.  Larger alignments need room to carve. */
        if (alignment <= 16) return allocator_malloc(size);
        return NULL;
    }

    unsigned char *payload = (unsigned char *)b + BLK_HDR_SZ;
    uintptr_t want = align_up((uintptr_t)payload, alignment);
    if (want < (uintptr_t)payload + BLK_HDR_SZ) want += alignment;
    /* want must also be at least BLK_HDR_SZ past the header start */
    if (want < (uintptr_t)b + BLK_HDR_SZ + BLK_HDR_SZ) want += alignment;
    size_t front = (size_t)(want - (uintptr_t)b); /* header-to-header bytes */
    if (front < BLK_HDR_SZ + MIN_SPLIT) {
        want += alignment;
        front += alignment;
    }

    /* Do NOT reuse b's header for the front remainder: its size may not
     * shrink to a 16-aligned payload.  Just drop the block from the free
     * list; coalesce() merges it with the tail remainder below. */
    if (prev) prev->next_free = b->next_free; else g_free_head = b->next_free;

    blk_t *nb = (blk_t *)want;
    nb->size = b->size - front; /* front already includes BLK_HDR_SZ */
    nb->free = 0;

    b->size = front - BLK_HDR_SZ; /* front is 16-aligned, so is b->size */
    b->free = 1;

    coalesce();
    rebuild_free_list();

    return (unsigned char *)nb + BLK_HDR_SZ;
}

void allocator_free(void *ptr) {
    if (!g_initialized || !ptr) return;
    blk_t *b = (blk_t *)((unsigned char *)ptr - BLK_HDR_SZ);
    if ((unsigned char *)b < g_pool_start ||
        (unsigned char *)b + BLK_HDR_SZ > g_pool_end) return;
    b->free = 1;
    coalesce();
    rebuild_free_list();
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) { allocator_free(ptr); return NULL; }

    blk_t *b = (blk_t *)((unsigned char *)ptr - BLK_HDR_SZ);
    size_t old_size = b->size;

    /* shrink in place if it still fits comfortably */
    size_t asize = align_up(new_size, 16);
    if (asize <= old_size) {
        if (old_size >= asize + BLK_HDR_SZ + MIN_SPLIT) {
            blk_t *rest = (blk_t *)((unsigned char *)b + BLK_HDR_SZ + asize);
            rest->size = old_size - asize - BLK_HDR_SZ;
            rest->free = 1;
            b->size = asize;
            coalesce();
            rebuild_free_list();
        }
        return ptr;
    }

    void *n = allocator_malloc(new_size);
    if (!n) return NULL;
    memcpy(n, ptr, old_size < new_size ? old_size : new_size);
    allocator_free(ptr);
    return n;
}
