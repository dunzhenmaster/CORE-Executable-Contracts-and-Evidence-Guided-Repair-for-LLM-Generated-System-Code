#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Simple first-fit free-list allocator over a caller-provided pool.
 * All bookkeeping lives in fixed statics owned by this module;
 * no system allocator, threads, signals, atomics, or filesystem use.
 */

typedef struct block {
    size_t size;            /* payload size in bytes */
    int free;               /* non-zero if block is free */
    struct block *next;     /* next block in address order */
} block_t;

#define ALIGNMENT ((size_t)16)

static unsigned char *g_pool;       /* start of managed pool */
static size_t g_pool_bytes;         /* total pool size */
static block_t *g_head;             /* first block descriptor (in-pool) */
static int g_initialized;           /* allocator_init called */

static size_t align_up(size_t n) {
    return (n + (ALIGNMENT - 1)) & ~(ALIGNMENT - 1);
}

static int ptr_in_pool(const unsigned char *p) {
    return p >= g_pool && p < g_pool + g_pool_bytes;
}

void allocator_init(void *pool, size_t pool_bytes) {
    /* Reserve the first bytes of the pool for the initial descriptor.
     * The descriptor must itself be 16-byte aligned for payload math,
     * so round the header footprint up. */
    size_t hdr = align_up(sizeof(block_t));
    if (pool == NULL || pool_bytes <= hdr) {
        g_pool = NULL;
        g_pool_bytes = 0;
        g_head = NULL;
        g_initialized = 0;
        return;
    }
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_head = (block_t *)pool;
    g_head->size = pool_bytes - hdr;
    g_head->free = 1;
    g_head->next = NULL;
    g_initialized = 1;
}

static void split_block(block_t *b, size_t want) {
    /* want is the aligned payload size for the used part */
    size_t hdr = align_up(sizeof(block_t));
    if (b->size >= want + hdr + ALIGNMENT) {
        block_t *nb = (block_t *)((unsigned char *)b + hdr + want);
        nb->size = b->size - want - hdr;
        nb->free = 1;
        nb->next = b->next;
        b->size = want;
        b->next = nb;
    }
}

static block_t *find_fit(size_t want) {
    block_t *b = g_head;
    while (b != NULL) {
        if (b->free && b->size >= want) {
            return b;
        }
        b = b->next;
    }
    return NULL;
}

static void coalesce(void) {
    block_t *b = g_head;
    while (b != NULL && b->next != NULL) {
        block_t *n = b->next;
        if (b->free && n->free &&
            (unsigned char *)b + align_up(sizeof(block_t)) + b->size ==
                (unsigned char *)n) {
            size_t hdr = align_up(sizeof(block_t));
            b->size += hdr + n->size;
            b->next = n->next;
        } else {
            b = b->next;
        }
    }
}

static void *alloc_from(block_t *b, size_t want) {
    split_block(b, want);
    b->free = 0;
    return (unsigned char *)b + align_up(sizeof(block_t));
}

void *allocator_malloc(size_t size) {
    if (!g_initialized || size == 0) {
        return NULL;
    }
    size_t want = align_up(size);
    block_t *b = find_fit(want);
    if (b == NULL) {
        return NULL;
    }
    return alloc_from(b, want);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_initialized || size == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL; /* alignment must be a power of two */
    }
    if (alignment <= ALIGNMENT) {
        return allocator_malloc(size);
    }

    /* Over-allocate, then carve a block whose payload starts at an
     * aligned address.  We search for a free block large enough to
     * hold the worst-case offset plus a usable leading fragment. */
    size_t hdr = align_up(sizeof(block_t));
    size_t want = align_up(size);
    size_t extra = alignment; /* worst-case misalignment slack */

    block_t *b = g_head;
    while (b != NULL) {
        if (b->free) {
            unsigned char *payload =
                (unsigned char *)b + hdr;
            uintptr_t addr = (uintptr_t)payload;
            size_t off = (size_t)((alignment - (addr % alignment)) % alignment);
            if (b->size >= off + want) {
                if (off == 0) {
                    return alloc_from(b, want);
                }
                /* shrink the head free block so the remaining free
                 * block's payload is aligned */
                block_t *nb = (block_t *)(payload + off - hdr);
                nb->size = b->size - off;
                nb->free = 1;
                nb->next = b->next;
                b->size = off - hdr;
                b->free = 1;
                b->next = nb;
                return alloc_from(nb, want);
            }
        }
        b = b->next;
    }
    (void)extra;
    return NULL;
}

void allocator_free(void *ptr) {
    if (!g_initialized || ptr == NULL) {
        return;
    }
    unsigned char *p = (unsigned char *)ptr;
    size_t hdr = align_up(sizeof(block_t));
    if (!ptr_in_pool(p - hdr)) {
        return; /* not ours */
    }
    block_t *b = (block_t *)(p - hdr);
    b->free = 1;
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    unsigned char *p = (unsigned char *)ptr;
    size_t hdr = align_up(sizeof(block_t));
    block_t *b = (block_t *)(p - hdr);
    size_t want = align_up(new_size);

    if (b->size >= want) {
        split_block(b, want); /* shrink in place, leaving tail free */
        return ptr;
    }

    /* try to grow into the physically adjacent next block */
    block_t *n = b->next;
    if (n != NULL && n->free &&
        (unsigned char *)b + hdr + b->size == (unsigned char *)n &&
        b->size + hdr + n->size >= want) {
        b->size += hdr + n->size;
        b->next = n->next;
        split_block(b, want);
        return ptr;
    }

    /* relocate */
    void *np = allocator_malloc(new_size);
    if (np == NULL) {
        return NULL;
    }
    memcpy(np, ptr, b->size < new_size ? b->size : new_size);
    allocator_free(ptr);
    return np;
}
