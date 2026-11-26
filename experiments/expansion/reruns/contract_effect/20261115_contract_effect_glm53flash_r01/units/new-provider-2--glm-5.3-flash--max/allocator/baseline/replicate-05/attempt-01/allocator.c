/*
 * allocator.c — single-file implementation of the interface in allocator.h.
 *
 * Design: first-fit allocator over the caller-provided pool. Every block
 * (used or free) carries a fixed-size header and all blocks are linked in
 * address order, so coalescing needs no footers. Payload start addresses
 * are computed from the real block address, so arbitrary power-of-two
 * alignments work even if the caller's pool pointer is not aligned.
 *
 * All state lives inside the pool plus two static pointers owned by this
 * module. No system allocator, threads, signals, atomics, or file I/O.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define MIN_ALIGN ((size_t)16) /* minimum payload alignment this module hands out */

typedef struct block_hdr {
    size_t total;           /* bytes from this block's start to the next block's start */
    size_t used;            /* 0 = free, nonzero = allocated */
    size_t hdr_size;        /* distance from block start to payload start (valid while used) */
    struct block_hdr *next; /* next block in address order; NULL marks the last block */
} block_hdr_t;

#define HDR_SIZE (sizeof(block_hdr_t))

static block_hdr_t *block_head; /* first block in the pool, or NULL when unusable */
static unsigned char *pool_end; /* one past the last usable pool byte */

static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1); /* a must be a power of two */
}

/* Merge b with the free blocks that follow it, keeping the invariant that
 * no two free blocks are adjacent. */
static void coalesce_forward(block_hdr_t *b)
{
    while (b->next != NULL && b->next->used == 0) {
        block_hdr_t *nx = b->next;
        b->total += nx->total;
        b->next = nx->next;
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    block_head = NULL;
    pool_end = (unsigned char *)pool + pool_bytes;

    uintptr_t start = ((uintptr_t)pool + (uintptr_t)(MIN_ALIGN - 1))
                      & ~(uintptr_t)(MIN_ALIGN - 1);
    if (start + HDR_SIZE > (uintptr_t)pool_end) {
        return; /* pool too small: every later allocation returns NULL */
    }

    block_head = (block_hdr_t *)start;
    block_head->total = (size_t)((uintptr_t)pool_end - start) - HDR_SIZE;
    block_head->used = 0;
    block_head->hdr_size = 0;
    block_head->next = NULL;
}

/* Core first-fit allocation. `alignment` must be a power of two (it is
 * raised to MIN_ALIGN, which satisfies any smaller power of two). */
static void *alloc_core(size_t alignment, size_t size)
{
    if (block_head == NULL) {
        return NULL;
    }
    if (alignment < MIN_ALIGN) {
        alignment = MIN_ALIGN;
    }
    if (size > (size_t)(pool_end - (unsigned char *)block_head)) {
        return NULL; /* cannot fit; also rules out overflow below */
    }

    for (block_hdr_t *b = block_head; b != NULL; b = b->next) {
        if (b->used != 0) {
            continue;
        }

        uintptr_t baddr = (uintptr_t)b;
        uintptr_t payload = (baddr + HDR_SIZE + (alignment - 1))
                            & ~(uintptr_t)(alignment - 1);
        size_t raw_need = (size_t)(payload - baddr) + size;
        if (b->total < raw_need) {
            continue;
        }

        /* Split the tail off when it can hold another block header. The
         * split point is rounded up to MIN_ALIGN so block starts stay
         * MIN_ALIGN-aligned for future payload computations. */
        size_t need = align_up(raw_need, MIN_ALIGN);
        if (b->total >= need + HDR_SIZE) {
            block_hdr_t *nb = (block_hdr_t *)(baddr + need);
            nb->total = b->total - need;
            nb->used = 0;
            nb->hdr_size = 0;
            nb->next = b->next;
            b->next = nb;
            b->total = need;
            coalesce_forward(nb);
        }

        b->used = 1;
        b->hdr_size = (size_t)(payload - baddr);
        return (void *)payload;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return alloc_core(MIN_ALIGN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL; /* alignment must be a nonzero power of two */
    }
    return alloc_core(alignment, size);
}

void allocator_free(void *ptr)
{
    if (ptr == NULL || block_head == NULL) {
        return;
    }

    block_hdr_t *prev = NULL;
    for (block_hdr_t *b = block_head; b != NULL; prev = b, b = b->next) {
        if (b->used != 0 && (uintptr_t)b + b->hdr_size == (uintptr_t)ptr) {
            block_hdr_t *cur = b;
            if (prev != NULL && prev->used == 0) {
                prev->total += b->total;
                prev->next = b->next;
                cur = prev;
            }
            cur->used = 0;
            cur->hdr_size = 0;
            coalesce_forward(cur);
            return;
        }
    }
    /* Pointer not handed out by this allocator (or already freed): ignore. */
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
    if (block_head == NULL) {
        return NULL;
    }
    if (new_size > (size_t)(pool_end - (unsigned char *)block_head)) {
        return NULL; /* original block is left untouched */
    }

    for (block_hdr_t *b = block_head; b != NULL; b = b->next) {
        if (b->used == 0 || (uintptr_t)b + b->hdr_size != (uintptr_t)ptr) {
            continue;
        }

        size_t cap = b->total - b->hdr_size; /* current payload capacity */

        if (new_size <= cap) {
            /* Shrink in place; release the tail when it can hold a header. */
            size_t need = align_up(b->hdr_size + new_size, MIN_ALIGN);
            if (b->total >= need + HDR_SIZE) {
                block_hdr_t *nb = (block_hdr_t *)((uintptr_t)b + need);
                nb->total = b->total - need;
                nb->used = 0;
                nb->hdr_size = 0;
                nb->next = b->next;
                b->next = nb;
                b->total = need;
                coalesce_forward(nb);
            }
            return ptr;
        }

        /* Grow: absorb following free blocks in place, keeping the payload
         * address (and thus the contents) unchanged. */
        while (b->next != NULL && b->next->used == 0
               && b->total < b->hdr_size + new_size) {
            block_hdr_t *nx = b->next;
            b->total += nx->total;
            b->next = nx->next;
        }
        if (b->total >= b->hdr_size + new_size) {
            size_t need = align_up(b->hdr_size + new_size, MIN_ALIGN);
            if (b->total >= need + HDR_SIZE) {
                block_hdr_t *nb = (block_hdr_t *)((uintptr_t)b + need);
                nb->total = b->total - need;
                nb->used = 0;
                nb->hdr_size = 0;
                nb->next = b->next;
                b->next = nb;
                b->total = need;
                coalesce_forward(nb);
            }
            return ptr;
        }

        /* Not enough room here: allocate elsewhere and move. */
        size_t old_bytes = cap; /* >= the size originally requested */
        void *np = alloc_core(MIN_ALIGN, new_size);
        if (np == NULL) {
            return NULL; /* original block is left intact */
        }
        memcpy(np, ptr, old_bytes < new_size ? old_bytes : new_size);
        allocator_free(ptr);
        return np;
    }
    return NULL; /* ptr is not owned by this pool */
}
