#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * A simple first-fit free-list allocator over a caller-provided pool.
 * All bookkeeping lives inside the pool itself as a linked list of
 * block headers, so no system allocator is ever called.
 *
 * Block layout inside the pool:
 *
 *   [ header | payload ... padding ... ]
 *
 * header:
 *   size_t  size     total block size in bytes (header + payload + padding)
 *   int     free     1 if block is free, 0 if in use
 *   void   *next     next block header in pool order (NULL for the last)
 *
 * Blocks are kept in address order and adjacent free blocks are coalesced
 * on free().
 */

typedef struct block_header {
    size_t size;            /* total bytes owned by this block, header included */
    int free;
    struct block_header *next;
} block_header;

#define HEADER_SIZE ((sizeof(block_header) + sizeof(size_t) - 1) / sizeof(size_t) * sizeof(size_t))

static unsigned char *g_pool = NULL;
static size_t g_pool_bytes = 0;
static block_header *g_first = NULL;

/* Round n up to a multiple of align (align must be a power of two). */
static size_t align_up(size_t n, size_t align)
{
    return (n + align - 1) & ~(align - 1);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    if (pool == NULL || pool_bytes < HEADER_SIZE) {
        g_pool = NULL;
        g_pool_bytes = 0;
        g_first = NULL;
        return;
    }

    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;

    /* Align the first header so payloads can be maximally aligned. */
    size_t offset = (size_t)((uintptr_t)g_pool % sizeof(size_t));
    if (offset != 0) {
        offset = sizeof(size_t) - offset;
    }
    if (offset + HEADER_SIZE > pool_bytes) {
        g_pool = NULL;
        g_pool_bytes = 0;
        g_first = NULL;
        return;
    }

    g_first = (block_header *)(g_pool + offset);
    g_first->size = pool_bytes - offset;
    g_first->free = 1;
    g_first->next = NULL;
}

/*
 * Split a free block so that it can serve a need-bytes request
 * (need already includes the header). Returns pointer to the
 * payload region of the (possibly shrunk) block.
 */
static void *split_and_take(block_header *blk, size_t need, size_t pad)
{
    if (blk->size >= need + HEADER_SIZE) {
        block_header *rest = (block_header *)((unsigned char *)blk + need);
        rest->size = blk->size - need;
        rest->free = 1;
        rest->next = blk->next;
        blk->next = rest;
        blk->size = need;
    }
    blk->free = 0;
    return (unsigned char *)blk + pad + HEADER_SIZE;
}

static void *alloc_internal(size_t payload_bytes, size_t payload_align)
{
    if (g_first == NULL || payload_bytes == 0) {
        return NULL;
    }

    /* Ensure alignment is at least pointer-sized and a power of two. */
    if (payload_align < sizeof(void *)) {
        payload_align = sizeof(void *);
    }
    if ((payload_align & (payload_align - 1)) != 0) {
        return NULL; /* not a power of two: unsupported */
    }

    for (block_header *blk = g_first; blk != NULL; blk = blk->next) {
        if (!blk->free) {
            continue;
        }

        unsigned char *payload = (unsigned char *)blk + HEADER_SIZE;
        size_t mis = (size_t)((uintptr_t)payload % payload_align);
        size_t pad = mis == 0 ? 0 : payload_align - mis;
        size_t need = HEADER_SIZE + pad + payload_bytes;

        if (blk->size >= need) {
            return split_and_take(blk, align_up(need, sizeof(size_t)), pad);
        }
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return alloc_internal(size, sizeof(void *));
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    return alloc_internal(size, alignment);
}

static int valid_ptr(void *ptr)
{
    if (ptr == NULL || g_pool == NULL) {
        return 0;
    }
    unsigned char *p = (unsigned char *)ptr;
    unsigned char *lo = g_pool;
    unsigned char *hi = g_pool + g_pool_bytes;
    if (p < lo + HEADER_SIZE || p > hi) {
        return 0;
    }
    /* Must point exactly at the start of some block's payload. */
    for (block_header *blk = g_first; blk != NULL; blk = blk->next) {
        if (p == (unsigned char *)blk + HEADER_SIZE) {
            return 1;
        }
    }
    return 0;
}

void allocator_free(void *ptr)
{
    if (!valid_ptr(ptr)) {
        return;
    }

    block_header *blk = (block_header *)((unsigned char *)ptr - HEADER_SIZE);
    blk->free = 1;

    /* Coalesce with the next block if it is free. */
    if (blk->next != NULL && blk->next->free) {
        blk->size += blk->next->size;
        blk->next = blk->next->next;
    }

    /* Coalesce with the previous block if it is free. */
    block_header *prev = NULL;
    for (block_header *cur = g_first; cur != NULL && cur != blk; cur = cur->next) {
        prev = cur;
    }
    if (prev != NULL && prev->free) {
        prev->size += blk->size;
        prev->next = blk->next;
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!valid_ptr(ptr)) {
        return NULL;
    }

    block_header *blk = (block_header *)((unsigned char *)ptr - HEADER_SIZE);
    size_t old_payload = blk->size - HEADER_SIZE;

    /* Shrink in place if the current block is big enough. */
    if (old_payload >= new_size) {
        return ptr;
    }

    /* Try to grow into an adjacent free block. */
    if (blk->next != NULL && blk->next->free &&
        blk->size + blk->next->size >= HEADER_SIZE + new_size) {
        blk->size += blk->next->size;
        blk->next = blk->next->next;
        /* Split if there is leftover space. */
        size_t need = HEADER_SIZE + new_size;
        if (blk->size >= need + HEADER_SIZE) {
            block_header *rest = (block_header *)((unsigned char *)blk + need);
            rest->size = blk->size - need;
            rest->free = 1;
            rest->next = blk->next;
            blk->next = rest;
            blk->size = need;
        }
        return (unsigned char *)blk + HEADER_SIZE;
    }

    /* Otherwise allocate fresh and copy. */
    void *fresh = allocator_malloc(new_size);
    if (fresh == NULL) {
        return NULL;
    }
    memcpy(fresh, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return fresh;
}
