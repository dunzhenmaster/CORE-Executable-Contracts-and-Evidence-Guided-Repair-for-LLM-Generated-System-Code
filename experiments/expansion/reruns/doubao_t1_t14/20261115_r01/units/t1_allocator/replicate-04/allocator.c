#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into blocks laid out in strict address order and chained
 * through their headers (an implicit free list: allocated and free blocks are
 * both on the chain). Allocation is first-fit with front splitting; free marks
 * a block free and coalesces every adjacent free pair on the chain.
 *
 * Every header starts on a 16-byte boundary and every payload is 16-byte
 * aligned, so ordinary allocations already satisfy aligned_alloc(16, ...).
 * Larger alignments are handled by placing the block header immediately before
 * an aligned payload address, turning the leading slack into a free block.
 */

#define ALIGN ((size_t)16)
#define MIN_PAYLOAD ALIGN

typedef struct block_header {
    size_t size;                  /* payload size in bytes, multiple of ALIGN */
    unsigned free;                /* nonzero when the block is free          */
    struct block_header *next;    /* next block in pool address order        */
} header_t;

/* Header size rounded up so payloads stay 16-byte aligned. */
#define HEADER_SIZE ((sizeof(header_t) + (ALIGN - 1)) & ~(size_t)(ALIGN - 1))

static unsigned char *g_pool_end;
static header_t *g_head;

static size_t align_up(size_t x)
{
    return (x + (ALIGN - 1)) & ~(size_t)(ALIGN - 1);
}

static size_t request_to_need(size_t size)
{
    size_t need = align_up(size < MIN_PAYLOAD ? MIN_PAYLOAD : size);
    if (need < size) {
        return 0; /* rounded size overflowed */
    }
    return need;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base = (uintptr_t)pool;
    uintptr_t aligned = (base + (ALIGN - 1)) & ~(uintptr_t)(ALIGN - 1);
    uintptr_t end = base + pool_bytes;

    g_head = NULL;
    g_pool_end = NULL;

    if (pool == NULL || end < aligned) {
        return;
    }

    uintptr_t managed_end = end & ~(uintptr_t)(ALIGN - 1);
    if (managed_end <= aligned) {
        return;
    }

    g_pool_end = (unsigned char *)managed_end;

    size_t capacity = (size_t)(managed_end - aligned);
    if (capacity < HEADER_SIZE + MIN_PAYLOAD) {
        return;
    }

    g_head = (header_t *)aligned;
    g_head->size = capacity - HEADER_SIZE;
    g_head->free = 1;
    g_head->next = NULL;
}

/* Split `need` payload bytes off the front of free block h. */
static void split_block(header_t *h, size_t need)
{
    size_t leftover = h->size - need;

    if (leftover >= HEADER_SIZE + MIN_PAYLOAD) {
        header_t *tail =
            (header_t *)((unsigned char *)h + HEADER_SIZE + need);
        tail->size = leftover - HEADER_SIZE;
        tail->free = 1;
        tail->next = h->next;
        h->size = need;
        h->next = tail;
    }
    h->free = 0;
}

/* Locate the block owning a user pointer, confirming it lies on the chain. */
static header_t *find_block(void *ptr)
{
    if (ptr == NULL) {
        return NULL;
    }
    header_t *candidate =
        (header_t *)((unsigned char *)ptr - HEADER_SIZE);
    for (header_t *h = g_head; h != NULL; h = h->next) {
        if (h == candidate) {
            return h;
        }
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    if (g_head == NULL) {
        return NULL;
    }
    size_t need = request_to_need(size);
    if (need == 0) {
        return NULL;
    }

    for (header_t *h = g_head; h != NULL; h = h->next) {
        if (h->free && h->size >= need) {
            split_block(h, need);
            return (unsigned char *)h + HEADER_SIZE;
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_head == NULL || alignment == 0 ||
        (alignment & (alignment - 1)) != 0) {
        return NULL; /* only power-of-two alignments are supported */
    }
    if (alignment < ALIGN) {
        alignment = ALIGN;
    }

    size_t need = request_to_need(size);
    if (need == 0) {
        return NULL;
    }

    for (header_t *h = g_head; h != NULL; h = h->next) {
        if (!h->free) {
            continue;
        }

        unsigned char *payload = (unsigned char *)h + HEADER_SIZE;
        unsigned char *block_end = payload + h->size;
        size_t old_size = h->size;
        header_t *old_next = h->next;

        /* Fast path: this block's own payload is already aligned. */
        if ((uintptr_t)payload % alignment == 0) {
            if (h->size >= need) {
                split_block(h, need);
                return payload;
            }
            continue;
        }

        /*
         * The aligned block header sits immediately before the user pointer,
         * so the first candidate header begins HEADER_SIZE bytes into the
         * current block's payload region. The leading slack stays as block h's
         * payload and must hold at least a minimum block; a zero-size slack is
         * skipped by advancing one alignment.
         */
        uintptr_t user =
            ((uintptr_t)payload + HEADER_SIZE + (alignment - 1)) &
            ~(uintptr_t)(alignment - 1);
        unsigned char *aligned_header = (unsigned char *)user - HEADER_SIZE;
        size_t gap = (size_t)(aligned_header - payload);

        while (gap < MIN_PAYLOAD) {
            user += alignment;
            aligned_header = (unsigned char *)user - HEADER_SIZE;
            gap = (size_t)(aligned_header - payload);
        }

        if ((unsigned char *)user + need > block_end) {
            continue;
        }

        /* Leading slack stays as free block h; the aligned block follows it. */
        header_t *ah = (header_t *)aligned_header;
        ah->free = 0;
        ah->size = need;
        ah->next = old_next;

        h->free = 1;
        h->size = gap;
        h->next = ah;

        /* Carve a free tail out of whatever space remains. */
        size_t consumed = gap + HEADER_SIZE + need;
        size_t leftover = old_size - consumed;
        if (leftover >= HEADER_SIZE + MIN_PAYLOAD) {
            header_t *tail = (header_t *)(user + need);
            tail->size = leftover - HEADER_SIZE;
            tail->free = 1;
            tail->next = old_next;
            ah->next = tail;
        }

        return (void *)user;
    }

    return NULL;
}

void allocator_free(void *ptr)
{
    header_t *h = find_block(ptr);
    if (h == NULL || h->free) {
        return;
    }

    h->free = 1;

    /* Coalesce adjacent free blocks along the address-ordered chain. */
    header_t *cur = g_head;
    while (cur != NULL && cur->next != NULL) {
        header_t *nx = cur->next;
        if (cur->free && nx->free) {
            cur->size += HEADER_SIZE + nx->size;
            cur->next = nx->next;
        } else {
            cur = cur->next;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }

    header_t *h = find_block(ptr);
    if (h == NULL) {
        return NULL;
    }

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    size_t need = request_to_need(new_size);
    if (need == 0) {
        return NULL;
    }

    if (need <= h->size) {
        split_block(h, need); /* shrinks in place when the remainder is usable */
        return ptr;
    }

    void *grown = allocator_malloc(new_size);
    if (grown == NULL) {
        return NULL; /* the original block is left untouched */
    }

    size_t copy_bytes = h->size < new_size ? h->size : new_size;
    memcpy(grown, ptr, copy_bytes);
    allocator_free(ptr);
    return grown;
}
