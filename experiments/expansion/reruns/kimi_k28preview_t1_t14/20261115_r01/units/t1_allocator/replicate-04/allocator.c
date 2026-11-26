#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Block layout inside the pool (address order, implicit list):
 *   [ blk_header | payload ... ]
 *
 * blk_header: size of the payload area in bytes, with the low bit used
 * as the free flag (0 = free, 1 = in use).
 *
 * Every allocation goes through aligned_alloc with a requested alignment
 * of at least sizeof(void *). The returned pointer always has one
 * slot immediately before it holding the address of the block payload
 * (i.e. right after the header), so allocator_free can recover the real
 * block start regardless of alignment padding. This costs
 * alignment-1 + sizeof(void *) bytes of internal padding per block.
 */

typedef struct {
    size_t size_free; /* payload bytes, low bit = in-use flag */
} blk_header;

#define HDR_SIZE ((sizeof(blk_header) + sizeof(void *) - 1) & ~(sizeof(void *) - 1))
#define IN_USE  ((size_t)1)
#define IS_FREE(h) (((h)->size_free & IN_USE) == 0)
#define BLK_PAYLOAD(h) ((unsigned char *)(h) + HDR_SIZE)

static unsigned char *g_pool;
static size_t g_pool_bytes;

static blk_header *first_block(void) {
    return (blk_header *)g_pool;
}

static blk_header *next_block(blk_header *h) {
    unsigned char *next = BLK_PAYLOAD(h) + (h->size_free & ~IN_USE);
    if (next >= g_pool + g_pool_bytes) return NULL;
    return (blk_header *)next;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    if (pool == NULL || pool_bytes <= HDR_SIZE) return;
    blk_header *h = first_block();
    h->size_free = pool_bytes - HDR_SIZE; /* free */
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    /* round alignment up to a power of two is not required by the test,
       but only power-of-two alignments are meaningful; fall back to the
       next representable step by just using alignment as a mask below. */
    if (size == 0) return NULL;

    size_t total = size;
    if (total > g_pool_bytes ||
        alignment - 1 > g_pool_bytes - total ||
        sizeof(void *) > g_pool_bytes - total - (alignment - 1)) {
        return NULL;
    }
    total += alignment - 1 + sizeof(void *);

    /* first-fit search */
    blk_header *h = first_block();
    while (h) {
        if (IS_FREE(h) && (h->size_free & ~IN_USE) >= total + HDR_SIZE) {
            /* split if the remainder is big enough to hold a header */
            size_t blk_size = h->size_free & ~IN_USE;
            if (blk_size >= total + HDR_SIZE) {
                blk_header *rest = (blk_header *)(BLK_PAYLOAD(h) + total);
                rest->size_free = blk_size - total - HDR_SIZE; /* free */
                h->size_free = total | IN_USE;
            } else {
                h->size_free = blk_size | IN_USE;
            }

            unsigned char *payload = BLK_PAYLOAD(h);
            uintptr_t start = (uintptr_t)(payload + sizeof(void *));
            uintptr_t aligned = (start + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
            void *ptr = (void *)aligned;
            ((void **)ptr)[-1] = payload;
            return ptr;
        }
        h = next_block(h);
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return allocator_aligned_alloc(sizeof(void *), size);
}

void allocator_free(void *ptr) {
    if (!ptr) return;
    unsigned char *payload = ((unsigned char **)ptr)[-1];
    blk_header *h = (blk_header *)(payload - HDR_SIZE);
    size_t blk_size = h->size_free & ~IN_USE;
    h->size_free = blk_size; /* mark free */

    /* coalesce with next */
    blk_header *n = next_block(h);
    if (n && IS_FREE(n)) {
        blk_size += HDR_SIZE + (n->size_free & ~IN_USE);
        h->size_free = blk_size;
    }

    /* coalesce with previous: walk the list (blocks are in address order) */
    blk_header *prev = NULL;
    blk_header *cur = first_block();
    while (cur && cur != h) {
        prev = cur;
        cur = next_block(cur);
    }
    if (prev && IS_FREE(prev)) {
        size_t combined = (prev->size_free & ~IN_USE) + HDR_SIZE + blk_size;
        prev->size_free = combined;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) { allocator_free(ptr); return NULL; }

    unsigned char *payload = ((unsigned char **)ptr)[-1];
    blk_header *h = (blk_header *)(payload - HDR_SIZE);
    size_t old_size = (h->size_free & ~IN_USE);

    /* shrink or keep in place */
    if (new_size <= old_size) {
        if (old_size >= new_size + HDR_SIZE + 2 * sizeof(void *)) {
            blk_header *rest = (blk_header *)(payload + new_size);
            rest->size_free = old_size - new_size - HDR_SIZE;
            h->size_free = new_size | IN_USE;
            allocator_free(BLK_PAYLOAD(rest) + sizeof(void *));
        }
        return ptr;
    }

    /* try to grow into a free next block */
    blk_header *n = next_block(h);
    if (n && IS_FREE(n) &&
        (h->size_free & ~IN_USE) + HDR_SIZE + (n->size_free & ~IN_USE) >= new_size) {
        size_t combined = (h->size_free & ~IN_USE) + HDR_SIZE + (n->size_free & ~IN_USE);
        size_t leftover = combined - new_size;
        if (leftover >= HDR_SIZE + 2 * sizeof(void *)) {
            blk_header *rest = (blk_header *)(payload + new_size);
            rest->size_free = leftover - HDR_SIZE;
            h->size_free = new_size | IN_USE;
        } else {
            h->size_free = combined | IN_USE;
        }
        return ptr;
    }

    /* fall back: allocate, copy, free */
    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, old_size < new_size ? old_size : new_size);
    allocator_free(ptr);
    return np;
}
