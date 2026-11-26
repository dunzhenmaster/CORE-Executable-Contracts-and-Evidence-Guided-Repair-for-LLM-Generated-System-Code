/*
 * allocator.c - fixed-pool memory allocator.
 *
 * Design:
 *  - All bookkeeping lives inside the caller-provided pool as block headers
 *    linked in address order (doubly linked), so adjacent blocks can be
 *    coalesced on free.
 *  - Allocation policy: first fit over the address-ordered block list.
 *  - Every block header is 16-byte aligned and every payload size is a
 *    multiple of 16, so any payload keeps 16-byte alignment.
 *  - A block's payload always starts exactly at (header + HDR_SIZE), which is
 *    what makes `free(ptr) == free(ptr - HDR_SIZE)` well defined.
 *  - Splitting only produces a tail/front free block when it can hold a header
 *    plus at least MIN_PAYLOAD usable bytes; the remainder is absorbed by the
 *    used block.
 *  - No system allocator calls; no allocation happens outside the pool.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct block {
    size_t size;        /* payload bytes, always a multiple of BLOCK_ALIGN */
    size_t used;        /* 1 if allocated, 0 if free */
    struct block *prev; /* previous block header in address order */
    struct block *next; /* next block header in address order */
} block_t;

#define BLOCK_ALIGN   16u
#define HDR_SIZE      ((size_t)sizeof(block_t)) /* 32 bytes on LP64 */
#define MIN_PAYLOAD   BLOCK_ALIGN
#define MIN_BLOCK     (HDR_SIZE + MIN_PAYLOAD)

static block_t *head = NULL;
static uintptr_t pool_lo = 0;   /* first usable (aligned) byte of the pool */
static uintptr_t pool_hi = 0;   /* one past the last usable (aligned) byte */
static size_t max_payload = 0;  /* largest payload the pool can serve at all */

static size_t align_up_size(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

static uintptr_t align_up_ptr(uintptr_t x, uintptr_t a) {
    return (x + a - 1) & ~(a - 1);
}

/* Cheap structural test: does `b` look like a block header inside the pool? */
static int header_in_pool(const block_t *b) {
    uintptr_t p = (uintptr_t)b;
    if (pool_hi <= pool_lo + HDR_SIZE || p < pool_lo)
        return 0;
    if (p > pool_hi - HDR_SIZE)
        return 0;
    return ((p - pool_lo) % BLOCK_ALIGN) == 0;
}

/* Is `ptr` the payload of a block that is currently allocated? */
static block_t *live_header(void *ptr) {
    block_t *b;

    if (!ptr || !head)
        return NULL;
    if ((uintptr_t)ptr < pool_lo + HDR_SIZE || (uintptr_t)ptr >= pool_hi)
        return NULL;
    b = (block_t *)((char *)ptr - HDR_SIZE);
    if (!header_in_pool(b) || !b->used)
        return NULL;
    if (b->prev) {
        if (!header_in_pool(b->prev) || b->prev->next != b)
            return NULL;
    } else if (b != head) {
        return NULL;
    }
    if (b->next) {
        if (!header_in_pool(b->next) || b->next->prev != b)
            return NULL;
    }
    return b;
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start, end;

    head = NULL;
    max_payload = 0;
    pool_lo = 0;
    pool_hi = 0;

    start = align_up_ptr((uintptr_t)pool, (uintptr_t)BLOCK_ALIGN);
    end = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(BLOCK_ALIGN - 1);
    if (end <= start || (size_t)(end - start) < MIN_BLOCK)
        return;

    pool_lo = start;
    pool_hi = end;

    head = (block_t *)start;
    head->size = (size_t)(end - start) - HDR_SIZE;
    head->used = 0;
    head->prev = NULL;
    head->next = NULL;
    max_payload = head->size;
}

/* Mark block `b` used with `need` payload bytes; split off a free tail when
 * the leftover is big enough to be a real block. */
static void *use_block(block_t *b, size_t need) {
    size_t rem = b->size - need;

    if (rem >= MIN_BLOCK) {
        block_t *tail = (block_t *)((char *)b + HDR_SIZE + need);
        tail->size = rem - HDR_SIZE;
        tail->used = 0;
        tail->prev = b;
        tail->next = b->next;
        if (tail->next)
            tail->next->prev = tail;
        b->next = tail;
        b->size = need;
    }
    b->used = 1;
    return (void *)((char *)b + HDR_SIZE);
}

/* Merge the following block into `b` if that block is free. */
static void coalesce_next(block_t *b) {
    block_t *n = b->next;

    if (!n || n->used)
        return;
    b->size += HDR_SIZE + n->size;
    b->next = n->next;
    if (b->next)
        b->next->prev = b;
}

/*
 * Carve a used block out of free block `b`, with the payload starting exactly
 * at `start` (which is 16-byte aligned and inside b's payload span).  Any gap
 * in front of `start` must either be zero or be able to hold a full free block
 * (HDR_SIZE + at least MIN_PAYLOAD bytes); in that case the leading space is
 * turned into its own free block whose payload really ends where the new
 * block's header begins.
 */
static void *carve(block_t *b, uintptr_t start, size_t need) {
    uintptr_t bstart = (uintptr_t)b;
    uintptr_t total_end = bstart + HDR_SIZE + b->size;
    uintptr_t hdr = start - HDR_SIZE;

    if (hdr != bstart) {
        /* front payload must fit a block: front >= HDR_SIZE + MIN_PAYLOAD */
        size_t front_payload = (size_t)(hdr - (bstart + HDR_SIZE));
        block_t *nb = (block_t *)hdr;

        if (front_payload < MIN_PAYLOAD)
            return NULL;

        b->size = front_payload;
        b->used = 0;

        nb->used = 1;
        nb->prev = b;
        nb->next = b->next;
        if (nb->next)
            nb->next->prev = nb;
        b->next = nb;
        nb->size = (size_t)(total_end - start);
        b = nb;
    }

    return use_block(b, need);
}

void *allocator_malloc(size_t size) {
    block_t *b;
    size_t need;

    if (size == 0 || size > max_payload)
        return NULL;
    need = align_up_size(size, BLOCK_ALIGN);
    if (need == 0 || need > max_payload)
        return NULL; /* overflow guard */

    for (b = head; b; b = b->next) {
        if (!b->used && b->size >= need)
            return use_block(b, need);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    block_t *b;
    size_t need;

    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment < sizeof(void *))
        return NULL;
    if ((alignment & (alignment - 1)) != 0)
        return NULL;
    if (size == 0 || size > max_payload)
        return NULL;
    need = align_up_size(size, BLOCK_ALIGN);
    if (need == 0 || need > max_payload)
        return NULL;

    /* BLOCK_ALIGN (16) is already a multiple of every alignment <= 16 */
    if (alignment <= BLOCK_ALIGN)
        return allocator_malloc(size);

    for (b = head; b; b = b->next) {
        uintptr_t bstart, payload0, target, total_end;

        if (b->used || b->size < need)
            continue;

        bstart = (uintptr_t)b;
        payload0 = bstart + HDR_SIZE;
        total_end = bstart + HDR_SIZE + b->size;

        if (payload0 > UINTPTR_MAX - ((uintptr_t)alignment - 1))
            continue;
        target = align_up_ptr(payload0, (uintptr_t)alignment);

        /* A nonzero front gap smaller than MIN_BLOCK cannot hold its own
         * block header, so step forward by one alignment unit instead of
         * letting the free block overlap the new block's header. */
        if (target != payload0 && target - payload0 < MIN_BLOCK) {
            if (target > UINTPTR_MAX - (uintptr_t)alignment)
                continue;
            target += (uintptr_t)alignment;
        }

        if (target > total_end || (size_t)(total_end - target) < need)
            continue;

        return carve(b, target, need);
    }
    return NULL;
}

void allocator_free(void *ptr) {
    block_t *b = live_header(ptr);

    if (!b)
        return;

    b->used = 0;
    coalesce_next(b);
    if (b->prev && !b->prev->used) {
        block_t *p = b->prev;
        p->size += HDR_SIZE + b->size;
        p->next = b->next;
        if (p->next)
            p->next->prev = p;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b;
    size_t need, usable;

    if (!ptr)
        return allocator_malloc(new_size); /* includes realloc(NULL, 0) -> NULL */

    b = live_header(ptr);
    if (!b)
        return NULL;

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > max_payload)
        return NULL; /* leave the original block untouched */
    need = align_up_size(new_size, BLOCK_ALIGN);
    if (need == 0 || need > max_payload)
        return NULL;

    usable = b->size;

    if (need <= usable) {
        /* shrink in place: give back a tail block when it is worth a header */
        if (usable - need >= MIN_BLOCK) {
            block_t *tail = (block_t *)((char *)ptr + need);
            tail->size = usable - need - HDR_SIZE;
            tail->used = 0;
            tail->prev = b;
            tail->next = b->next;
            if (tail->next)
                tail->next->prev = tail;
            b->next = tail;
            b->size = need;
            coalesce_next(tail);
        }
        return ptr;
    }

    /* grow: absorb the following free block when it makes room */
    if (b->next && !b->next->used &&
        b->size + HDR_SIZE + b->next->size >= need) {
        coalesce_next(b);
        use_block(b, need);
        return ptr;
    }

    /* move to a fresh block; on failure the original stays intact */
    {
        void *np = allocator_malloc(new_size);
        if (!np)
            return NULL;
        memcpy(np, ptr, usable < new_size ? usable : new_size);
        allocator_free(ptr);
        return np;
    }
}
