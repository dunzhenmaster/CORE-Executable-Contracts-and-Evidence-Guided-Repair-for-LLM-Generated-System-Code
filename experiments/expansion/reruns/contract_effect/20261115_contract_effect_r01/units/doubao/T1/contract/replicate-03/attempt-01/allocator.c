#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into contiguous blocks.  Every block starts with a
 * 16-byte header; the payload follows immediately.  Blocks are reachable
 * implicitly by walking sizes from the first block (no embedded free-list
 * pointers, so freed payload memory is fully reusable).
 *
 *   header: raw_size  (payload size in bytes, always a multiple of 8;
 *                      bit 0 holds the free flag)
 *           user_size (size requested by the caller, 0 for free blocks)
 *
 * User pointers are never the raw payload start.  For every allocation the
 * user pointer is the suitably aligned address at least 8 bytes into the
 * payload, and the block header pointer is stored in the 8 bytes immediately
 * preceding it.  This makes free()/realloc() uniform for plain and aligned
 * allocations.
 */

#define ALIGN_BYTES ((size_t)sizeof(void *))      /* 8 on 64-bit */
#define FREE_BIT    ((size_t)0x1)
#define HDR_SIZE    ((size_t)sizeof(block_t))

typedef struct block {
    size_t raw_size;   /* payload size (multiple of ALIGN_BYTES) | FREE_BIT */
    size_t user_size;  /* caller-requested size; 0 while free */
} block_t;

static unsigned char *g_base;
static unsigned char *g_end;
static block_t       *g_first;

static size_t align_up(size_t value, size_t alignment) {
    return (value + (alignment - 1)) & ~(alignment - 1);
}

static size_t payload_size(const block_t *h) {
    return h->raw_size & ~(ALIGN_BYTES - 1);
}

static block_t *next_block(block_t *h) {
    unsigned char *p = (unsigned char *)h + HDR_SIZE + payload_size(h);
    if (p >= g_end) {
        return NULL;
    }
    return (block_t *)p;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_base = (unsigned char *)pool;
    g_end  = g_base + pool_bytes;

    uintptr_t start = align_up((uintptr_t)g_base, ALIGN_BYTES);
    if (start == 0 || (unsigned char *)start + HDR_SIZE > g_end) {
        g_first = NULL;
        return;
    }

    g_first = (block_t *)start;
    size_t payload = (size_t)(g_end - (unsigned char *)g_first) - HDR_SIZE;
    payload &= ~(ALIGN_BYTES - 1);

    g_first->raw_size  = payload | FREE_BIT;
    g_first->user_size = 0;
}

static void *alloc_internal(size_t alignment, size_t size) {
    if (size == 0 || g_first == NULL) {
        return NULL;
    }
    /* Overflow guard for size + alignment + (ALIGN_BYTES - 1). */
    if (size > SIZE_MAX - alignment - (ALIGN_BYTES - 1)) {
        return NULL;
    }

    /*
     * The user pointer sits delta bytes into the payload where
     * ALIGN_BYTES <= delta <= alignment (see alignment math below), so the
     * payload must hold delta bytes of gap plus `size` user bytes.
     */
    size_t need = align_up(size + alignment + (ALIGN_BYTES - 1), ALIGN_BYTES);

    for (block_t *h = g_first; h != NULL; h = next_block(h)) {
        if (!(h->raw_size & FREE_BIT)) {
            continue;
        }
        size_t psize = payload_size(h);
        if (psize < need) {
            continue;
        }

        /* Split off a trailing free fragment when a full block fits. */
        if (psize - need >= HDR_SIZE + ALIGN_BYTES) {
            block_t *fragment = (block_t *)((unsigned char *)h + HDR_SIZE + need);
            fragment->raw_size  = (psize - need - HDR_SIZE) | FREE_BIT;
            fragment->user_size = 0;
            h->raw_size = need;              /* free bit cleared */
        } else {
            h->raw_size = psize;             /* keep whole block, clear free bit */
        }
        h->user_size = size;

        unsigned char *payload = (unsigned char *)h + HDR_SIZE;
        unsigned char *user =
            (unsigned char *)align_up((uintptr_t)payload + ALIGN_BYTES, alignment);

        /* Remember the owning header directly in front of the user pointer. */
        memcpy(user - sizeof(void *), &h, sizeof(h));
        return user;
    }

    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_internal(ALIGN_BYTES, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || alignment == 0) {
        return NULL;
    }
    if ((alignment & (alignment - 1)) != 0) {
        return NULL;                         /* not a power of two */
    }
    if ((alignment % ALIGN_BYTES) != 0) {
        return NULL;                         /* not a multiple of sizeof(void*) */
    }
    return alloc_internal(alignment, size);
}

void allocator_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    block_t *h;
    memcpy(&h, (unsigned char *)ptr - sizeof(void *), sizeof(h));

    if (h->raw_size & FREE_BIT) {
        return;                             /* tolerate double free */
    }

    h->raw_size  = payload_size(h) | FREE_BIT;
    h->user_size = 0;

    /* Coalesce with the following block when it is free. */
    block_t *n = next_block(h);
    if (n != NULL && (n->raw_size & FREE_BIT)) {
        size_t merged = payload_size(h) + HDR_SIZE + payload_size(n);
        h->raw_size = merged | FREE_BIT;
    }

    /* Coalesce with the preceding free block (walk from the pool start). */
    for (block_t *p = g_first; p != NULL && p != h; p = next_block(p)) {
        if (next_block(p) == h && (p->raw_size & FREE_BIT)) {
            size_t merged = payload_size(p) + HDR_SIZE + payload_size(h);
            p->raw_size = merged | FREE_BIT;
            break;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    block_t *old_block;
    memcpy(&old_block, (unsigned char *)ptr - sizeof(void *), sizeof(old_block));
    size_t old_size = old_block->user_size;

    /* Allocate first: on failure the original block stays untouched. */
    void *moved = allocator_malloc(new_size);
    if (moved == NULL) {
        return NULL;
    }

    size_t copy_bytes = old_size < new_size ? old_size : new_size;
    memcpy(moved, ptr, copy_bytes);
    allocator_free(ptr);
    return moved;
}
