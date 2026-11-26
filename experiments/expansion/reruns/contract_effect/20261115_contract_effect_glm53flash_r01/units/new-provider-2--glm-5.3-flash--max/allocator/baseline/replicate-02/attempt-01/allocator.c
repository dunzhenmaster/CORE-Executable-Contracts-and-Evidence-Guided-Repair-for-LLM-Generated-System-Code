/*
 * allocator.c — fixed-pool allocator.
 *
 * All bookkeeping lives in block headers inside the caller-provided pool,
 * plus a few fixed statics owned by this module. No system allocator, no
 * threads, no signals, no atomics.
 *
 * Layout: an address-ordered doubly-linked list of blocks covering the
 * usable pool; each block is [header][data region]. Allocated blocks carry
 * MAGIC_ALLOC, free blocks MAGIC_FREE. free() coalesces with immediate
 * neighbours; malloc uses first fit with tail splitting.
 *
 * Payloads: for size_t alignment <= 16 the payload starts right after the
 * header (16-aligned, since headers and block sizes are multiples of 16).
 * For larger alignments the payload is placed at an aligned offset inside
 * the block and a back-pointer to the header is stored in the 8 bytes
 * directly before the payload, which free()/realloc() use to find it.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define GRANULE ((size_t)16)
#define FLAG_ALIGNED 1u
#define MAGIC_ALLOC 0xA110C8EDu /* low nibble != 0: keeps header_of safe */
#define MAGIC_FREE 0x5FEE57EDu

typedef struct block {
    struct block *prev; /* neighbouring block at lower address  */
    struct block *next; /* neighbouring block at higher address */
    size_t data_bytes;  /* bytes in the data region after the header */
    size_t gap;         /* header end -> payload distance (aligned allocs) */
    unsigned magic;
    unsigned flags;
} block_t;

#define HDR_SIZE (((sizeof(block_t)) + (GRANULE - 1)) / GRANULE * GRANULE)
#define MIN_SPLIT (HDR_SIZE + GRANULE)

static block_t *g_head;     /* first block in address order */
static uintptr_t g_pool_lo; /* usable pool bounds */
static uintptr_t g_pool_hi;
static size_t g_pool_total; /* usable pool bytes */

static size_t round16(size_t n) {
    return (n + (GRANULE - 1)) & ~(GRANULE - 1);
}

static uintptr_t align_up(uintptr_t x, size_t a) {
    return (x + (a - 1)) / a * a;
}

static void remove_from_list(block_t *b) {
    if (b->prev)
        b->prev->next = b->next;
    else
        g_head = b->next;
    if (b->next)
        b->next->prev = b->prev;
}

/* Split the tail off block b, keeping need16 bytes in b. Caller guarantees
 * b->data_bytes >= need16 + MIN_SPLIT and need16 is a multiple of 16. */
static void split_block(block_t *b, size_t need16) {
    block_t *r = (block_t *)((unsigned char *)b + HDR_SIZE + need16);
    r->prev = b;
    r->next = b->next;
    if (r->next)
        r->next->prev = r;
    b->next = r;
    r->data_bytes = b->data_bytes - need16 - HDR_SIZE;
    r->gap = 0;
    r->flags = 0;
    r->magic = MAGIC_FREE;
    b->data_bytes = need16;
    if (r->next && r->next->magic == MAGIC_FREE) {
        r->data_bytes += HDR_SIZE + r->next->data_bytes;
        remove_from_list(r->next);
    }
}

/* Map a payload pointer back to its block header, validating strictly.
 * Returns NULL for foreign, stale or interior pointers. */
static block_t *header_of(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;
    uintptr_t up = (uintptr_t)p;

    if (up < g_pool_lo || up >= g_pool_hi)
        return NULL;

    /* Aligned allocation: back-pointer sits in the 8 bytes before p. */
    if (up >= g_pool_lo + sizeof(void *)) {
        void *cand = *(void **)(p - sizeof(void *));
        block_t *b = (block_t *)cand;
        uintptr_t ub = (uintptr_t)b;
        if (ub >= g_pool_lo && ub < g_pool_hi && (ub & (GRANULE - 1)) == 0 &&
            b->magic == MAGIC_ALLOC && (b->flags & FLAG_ALIGNED) != 0u &&
            (unsigned char *)b + HDR_SIZE + b->gap == p)
            return b;
    }

    /* Plain allocation: header directly precedes the payload. */
    {
        block_t *h = (block_t *)(p - HDR_SIZE);
        uintptr_t uh = (uintptr_t)h;
        if (uh >= g_pool_lo && h->magic == MAGIC_ALLOC &&
            (h->flags & FLAG_ALIGNED) == 0u && h->gap == 0 &&
            (unsigned char *)h + HDR_SIZE == p)
            return h;
    }
    return NULL;
}

/* Core allocation. alignment must be >= GRANULE. */
static void *alloc_core(size_t size, size_t alignment) {
    if (g_head == NULL || size > g_pool_total || alignment > g_pool_total)
        return NULL;

    size_t size_r = (size == 0) ? GRANULE : round16(size);

    for (block_t *b = g_head; b != NULL; b = b->next) {
        size_t db, exact, gap;

        if (b->magic != MAGIC_FREE)
            continue;
        db = b->data_bytes;

        if (alignment <= GRANULE) {
            gap = 0;
            exact = size_r;
        } else {
            unsigned char *d = (unsigned char *)b + HDR_SIZE;
            uintptr_t p = align_up((uintptr_t)d + sizeof(void *), alignment);
            gap = (size_t)(p - (uintptr_t)d);
            exact = round16(gap + size_r);
        }

        if (db < exact)
            continue;

        if (db - exact >= MIN_SPLIT)
            split_block(b, exact);

        b->magic = MAGIC_ALLOC;
        b->flags = (alignment > GRANULE) ? FLAG_ALIGNED : 0u;
        b->gap = gap;

        unsigned char *payload = (unsigned char *)b + HDR_SIZE + gap;
        if (alignment > GRANULE)
            *(void **)(payload - sizeof(void *)) = b;
        return payload;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_head = NULL;
    g_pool_lo = 0;
    g_pool_hi = 0;
    g_pool_total = 0;

    if (pool == NULL || pool_bytes < HDR_SIZE + GRANULE)
        return;

    uintptr_t start = align_up((uintptr_t)pool, GRANULE);
    uintptr_t base = (uintptr_t)pool;
    if (start - base > pool_bytes)
        return;

    size_t bytes = pool_bytes - (size_t)(start - base);
    bytes &= ~(GRANULE - 1);
    if (bytes < HDR_SIZE + GRANULE)
        return;

    block_t *b = (block_t *)start;
    b->prev = NULL;
    b->next = NULL;
    b->data_bytes = bytes - HDR_SIZE;
    b->gap = 0;
    b->flags = 0;
    b->magic = MAGIC_FREE;

    g_head = b;
    g_pool_lo = start;
    g_pool_hi = start + bytes;
    g_pool_total = bytes;
}

void *allocator_malloc(size_t size) {
    return alloc_core(size, GRANULE);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment <= GRANULE)
        return alloc_core(size, GRANULE);
    return alloc_core(size, alignment);
}

void allocator_free(void *ptr) {
    if (ptr == NULL)
        return;

    block_t *b = header_of(ptr);
    if (b == NULL)
        return; /* foreign / stale pointer: ignore */

    /* Coalesce with the next block if it is free. */
    block_t *n = b->next;
    if (n != NULL && n->magic == MAGIC_FREE) {
        b->data_bytes += HDR_SIZE + n->data_bytes;
        remove_from_list(n);
    }

    /* Coalesce into the previous block if it is free. */
    block_t *pv = b->prev;
    if (pv != NULL && pv->magic == MAGIC_FREE) {
        pv->data_bytes += HDR_SIZE + b->data_bytes;
        remove_from_list(b);
        b = pv;
    }

    b->magic = MAGIC_FREE;
    b->flags = 0;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > g_pool_total)
        return NULL;

    block_t *b = header_of(ptr);
    if (b == NULL)
        return NULL;

    unsigned char *payload = (unsigned char *)ptr;
    size_t cap = b->data_bytes - b->gap;
    size_t need_r = round16(new_size);

    if (need_r <= cap) {
        /* Shrink in place; carve off the tail when the layout allows it. */
        if (b->gap == 0 && b->data_bytes - need_r >= MIN_SPLIT)
            split_block(b, need_r);
        return ptr;
    }

    /* Grow: absorb the next block in place if it is free and big enough. */
    block_t *n = b->next;
    if (n != NULL && n->magic == MAGIC_FREE &&
        b->data_bytes + HDR_SIZE + n->data_bytes >= need_r + b->gap) {
        b->data_bytes += HDR_SIZE + n->data_bytes;
        remove_from_list(n);
        if (b->gap == 0 && b->data_bytes - need_r >= MIN_SPLIT)
            split_block(b, need_r);
        return ptr;
    }

    /* Otherwise move: allocate, copy, free. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;
    memcpy(np, payload, (cap < new_size) ? cap : new_size);
    allocator_free(ptr);
    return np;
}
