#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator: free-list with address-ordered insertion and
 * coalescing of adjacent free blocks. All bookkeeping lives inside the
 * pool (a header precedes every payload) plus one static list head.
 */

typedef struct block {
    size_t payload_size;      /* payload bytes (excluding header)      */
    struct block *next_free;  /* valid only while the block is free    */
    size_t pad0;              /* keeps header size a multiple of 16    */
    size_t pad1;              /*   (4 x 8 = 32 bytes on 64-bit)        */
} block_t;

#define HEADER_SIZE ((size_t)sizeof(block_t)) /* 32 bytes on 64-bit     */
#define MIN_ALIGN   ((size_t)16)
#define MIN_SPLIT   (HEADER_SIZE + MIN_ALIGN)

static block_t *free_head; /* address-ordered free list, or NULL */
static int initialized;

static size_t align_up(size_t x, size_t a) {
    return (x + (a - 1)) & ~(a - 1);
}

static block_t *block_from_payload(void *ptr) {
    return (block_t *)((unsigned char *)ptr - HEADER_SIZE);
}

void allocator_init(void *pool, size_t pool_bytes) {
    free_head = 0;
    initialized = 0;
    if (!pool || pool_bytes < MIN_SPLIT) {
        return;
    }
    /* Align the first block up so every payload is at least 16-aligned. */
    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned = (start + (MIN_ALIGN - 1)) & ~(uintptr_t)(MIN_ALIGN - 1);
    size_t waste = (size_t)(aligned - start);
    if (pool_bytes - waste < MIN_SPLIT) {
        return;
    }
    block_t *b = (block_t *)aligned;
    b->payload_size = pool_bytes - waste - HEADER_SIZE;
    b->next_free = 0;
    free_head = b;
    initialized = 1;
}

/*
 * Allocate `want` payload bytes from free block b, where `link` points at
 * the list slot that currently references b. On return that slot references
 * the remainder (if split) or b's successor (if taken whole).
 */
static void *carve(block_t **link, block_t *b, size_t want) {
    if (b->payload_size >= want + MIN_SPLIT) {
        block_t *rest = (block_t *)((unsigned char *)b + HEADER_SIZE + want);
        rest->payload_size = b->payload_size - want - HEADER_SIZE;
        rest->next_free = b->next_free;
        *link = rest;
        b->payload_size = want;
    } else {
        *link = b->next_free;
    }
    b->next_free = 0; /* b is now allocated */
    return (unsigned char *)b + HEADER_SIZE;
}

void *allocator_malloc(size_t size) {
    if (!initialized || size == 0) {
        return 0;
    }
    size = align_up(size, MIN_ALIGN);
    block_t **link = &free_head;
    while (*link) {
        block_t *b = *link;
        if (b->payload_size >= size) {
            return carve(link, b, size);
        }
        link = &b->next_free;
    }
    return 0;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!initialized || size == 0) {
        return 0;
    }
    if (alignment < MIN_ALIGN || (alignment & (alignment - 1)) != 0) {
        return 0; /* invalid alignment */
    }
    size = align_up(size, MIN_ALIGN);
    if (alignment <= MIN_ALIGN) {
        return allocator_malloc(size);
    }
    block_t **link = &free_head;
    while (*link) {
        block_t *b = *link;
        unsigned char *start = (unsigned char *)b;
        unsigned char *payload =
            (unsigned char *)align_up((uintptr_t)(start + HEADER_SIZE), alignment);
        size_t prefix = (size_t)(payload - HEADER_SIZE - start);
        if (b->payload_size >= prefix + size) {
            /* Unlink b from the free list. */
            *link = b->next_free;
            /* Return the leading gap (if reusable) to the free list. */
            if (prefix >= MIN_SPLIT) {
                block_t *lead = b;
                lead->payload_size = prefix - HEADER_SIZE;
                lead->next_free = free_head;
                free_head = lead;
            }
            block_t *blk = (block_t *)(payload - HEADER_SIZE);
            blk->payload_size = b->payload_size - prefix;
            return carve(&free_head, blk, size);
        }
        link = &b->next_free;
    }
    return 0;
}

void allocator_free(void *ptr) {
    if (!initialized || !ptr) {
        return;
    }
    block_t *b = block_from_payload(ptr);
    /* Insert address-ordered, coalescing with neighbours. */
    block_t *prev = 0;
    block_t **link = &free_head;
    while (*link && *link < b) {
        prev = *link;
        link = &(*link)->next_free;
    }
    b->next_free = *link;
    *link = b;
    /* Coalesce backward. */
    if (prev && (unsigned char *)prev + HEADER_SIZE + prev->payload_size ==
                     (unsigned char *)b) {
        prev->payload_size += HEADER_SIZE + b->payload_size;
        prev->next_free = b->next_free;
        b = prev;
    }
    /* Coalesce forward. */
    block_t *next = b->next_free;
    if (next && (unsigned char *)b + HEADER_SIZE + b->payload_size ==
                     (unsigned char *)next) {
        b->payload_size += HEADER_SIZE + next->payload_size;
        b->next_free = next->next_free;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return 0;
    }
    block_t *b = block_from_payload(ptr);
    size_t old_size = b->payload_size;
    void *np = allocator_malloc(new_size);
    if (!np) {
        return 0;
    }
    memcpy(np, ptr, old_size < new_size ? old_size : new_size);
    allocator_free(ptr);
    return np;
}
