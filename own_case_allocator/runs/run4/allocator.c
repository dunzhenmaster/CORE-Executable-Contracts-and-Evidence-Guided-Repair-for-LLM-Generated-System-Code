/*
 * allocator.c - fixed-pool memory allocator.
 *
 * Design:
 *  - All bookkeeping lives inside the caller-provided pool as block headers
 *    linked in address order (doubly linked), so adjacent blocks can be
 *    coalesced on free.
 *  - Allocation policy: first fit over the address-ordered block list.
 *  - Blocks are split when a request leaves a large enough remainder
 *    (header + minimum payload); tiny remainders are absorbed into the
 *    used block to keep every header 16-byte aligned.
 *  - No system allocator calls.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct block {
    size_t size;        /* payload bytes, always a multiple of 16 */
    size_t used;        /* 1 if allocated, 0 if free */
    struct block *prev; /* previous block header in address order */
    struct block *next; /* next block header in address order */
} block_t;

#define BLOCK_ALIGN   16u
#define HDR_SIZE      sizeof(block_t)      /* 32 bytes on LP64 */
#define MIN_PAYLOAD   16u
#define MIN_BLOCK     (HDR_SIZE + MIN_PAYLOAD)

static block_t *head = NULL;
static size_t max_payload = 0; /* largest payload the pool can serve */

static size_t align_up(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

static uintptr_t align_up_p(uintptr_t x, uintptr_t a) {
    return (x + a - 1) & ~(a - 1);
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start = align_up_p((uintptr_t)pool, BLOCK_ALIGN);
    uintptr_t end = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(BLOCK_ALIGN - 1);

    head = NULL;
    max_payload = 0;

    if (end <= start || end - start < MIN_BLOCK)
        return;

    head = (block_t *)start;
    head->size = (size_t)(end - start) - HDR_SIZE;
    head->used = 0;
    head->prev = NULL;
    head->next = NULL;
    max_payload = head->size;
}

/*
 * Carve a used block out of free block `b`, with the payload starting at
 * `start` (must satisfy: start >= (char*)b + HDR_SIZE and
 * start + need <= (char*)b + HDR_SIZE + b->size, and if start leaves a
 * nonzero gap before the payload, that gap must be >= MIN_BLOCK).
 * Returns the payload pointer, or NULL if preconditions are violated.
 */
static void *carve(block_t *b, uintptr_t start, size_t need) {
    uintptr_t bstart = (uintptr_t)b;
    uintptr_t total_end = bstart + HDR_SIZE + b->size;
    size_t front = (size_t)(start - (bstart + HDR_SIZE));
    size_t avail;

    if (front != 0) {
        block_t *nb;
        if (front < MIN_BLOCK)
            return NULL; /* cannot fit a front header */
        nb = (block_t *)(start - HDR_SIZE);
        nb->prev = b;
        nb->next = b->next;
        if (nb->next)
            nb->next->prev = nb;
        b->next = nb;
        b->size = front;
        b->used = 0;
        b = nb;
    }

    avail = (size_t)(total_end - (start + need));

    if (avail >= MIN_BLOCK) {
        block_t *tail = (block_t *)(start + need);
        tail->size = avail - HDR_SIZE;
        tail->used = 0;
        tail->prev = b;
        tail->next = b->next;
        if (tail->next)
            tail->next->prev = tail;
        b->next = tail;
        b->size = need;
    } else {
        /* absorb the tiny remainder into the used block */
        b->size = need + avail;
    }
    b->used = 1;

    return (void *)start;
}

static size_t norm_size(size_t size) {
    if (size > max_payload)
        return 0; /* would overflow or is oversized */
    return align_up(size ? size : 1, BLOCK_ALIGN);
}

void *allocator_malloc(size_t size) {
    block_t *b;
    size_t need = norm_size(size);
    if (need == 0 && size != 0)
        return NULL;

    for (b = head; b; b = b->next) {
        if (!b->used && b->size >= need)
            return carve(b, (uintptr_t)b + HDR_SIZE, need);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    block_t *b;
    size_t need;

    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment <= BLOCK_ALIGN)
        return allocator_malloc(size);

    need = norm_size(size);
    if (need == 0 && size != 0)
        return NULL;

    for (b = head; b; b = b->next) {
        uintptr_t bstart, payload0, target, total_end;
        size_t front;

        if (b->used || b->size < need)
            continue;

        bstart = (uintptr_t)b;
        payload0 = bstart + HDR_SIZE;
        target = align_up_p(payload0, (uintptr_t)alignment);
        front = (size_t)(target - payload0);
        total_end = bstart + HDR_SIZE + b->size;

        if (front != 0 && front < MIN_BLOCK) {
            /* gap too small to hold a front header; bump one alignment step */
            target += (uintptr_t)alignment;
            front += alignment;
        }
        if (front != 0 && front < MIN_BLOCK)
            continue;
        if (target + need > total_end)
            continue;

        return carve(b, target, need);
    }
    return NULL;
}

void allocator_free(void *ptr) {
    block_t *b;

    if (!ptr)
        return;
    b = (block_t *)((char *)ptr - HDR_SIZE);
    if (head == NULL || b < head || b->used == 0)
        return; /* not a pointer we handed out; ignore */

    b->used = 0;

    /* coalesce with next */
    if (b->next && !b->next->used) {
        block_t *n = b->next;
        b->size += HDR_SIZE + n->size;
        b->next = n->next;
        if (b->next)
            b->next->prev = b;
    }

    /* coalesce with previous */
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
    size_t need, old_size;

    if (!ptr)
        return allocator_malloc(new_size);
    if (head == NULL)
        return NULL;

    need = norm_size(new_size);
    if (need == 0 && new_size != 0)
        return NULL;

    b = (block_t *)((char *)ptr - HDR_SIZE);
    if (b->used == 0)
        return NULL; /* invalid pointer */
    old_size = b->size;

    if (need <= old_size) {
        /* shrink (or same size): split off a tail if worthwhile */
        size_t leftover = old_size - need;
        if (leftover >= MIN_BLOCK) {
            block_t *tail = (block_t *)((char *)ptr + need);
            tail->size = leftover - HDR_SIZE;
            tail->used = 0;
            tail->prev = b;
            tail->next = b->next;
            if (tail->next)
                tail->next->prev = tail;
            b->next = tail;
            b->size = need;
            allocator_free((void *)((char *)tail + HDR_SIZE)); /* coalesce tail with rest */
        }
        return ptr;
    }

    /* grow: try to absorb the following free block(s) in place */
    if (b->next && !b->next->used) {
        block_t *n = b->next;
        size_t combined = b->size + HDR_SIZE + n->size;
        if (need <= combined) {
            size_t leftover = combined - need;
            b->next = n->next;
            if (b->next)
                b->next->prev = b;
            if (leftover >= MIN_BLOCK) {
                block_t *tail = (block_t *)((char *)ptr + need);
                tail->size = leftover - HDR_SIZE;
                tail->used = 0;
                tail->prev = b;
                tail->next = b->next;
                if (tail->next)
                    tail->next->prev = tail;
                b->next = tail;
                b->size = need;
            } else {
                b->size = combined;
            }
            b->used = 1;
            return ptr;
        }
    }

    /* fall back to allocate-copy-free */
    {
        void *np = allocator_malloc(new_size);
        if (!np)
            return NULL;
        memcpy(np, ptr, old_size < new_size ? old_size : new_size);
        allocator_free(ptr);
        return np;
    }
}
