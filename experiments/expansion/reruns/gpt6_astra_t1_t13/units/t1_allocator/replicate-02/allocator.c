#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Every list node describes one contiguous extent of the managed pool. */
typedef struct block block;
struct block {
    size_t span;
    size_t requested;
    size_t data_offset;
    size_t alignment;
    block *prev;
    block *next;
};

#define BASE_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define HEADER_BYTES \
    (((sizeof(block) + BASE_ALIGNMENT - 1) / BASE_ALIGNMENT) * BASE_ALIGNMENT)
#define MIN_BLOCK_BYTES (HEADER_BYTES + BASE_ALIGNMENT)

static block *first_block;

static int round_size(size_t value, size_t alignment, size_t *result)
{
    size_t remainder = value % alignment;
    size_t padding = remainder ? alignment - remainder : 0;
    if (value > SIZE_MAX - padding)
        return 0;
    *result = value + padding;
    return 1;
}

static void make_free(block *b, size_t span, block *prev, block *next)
{
    b->span = span;
    b->requested = 0;
    b->data_offset = 0;
    b->alignment = 0;
    b->prev = prev;
    b->next = next;
}

/* The list is in address order, so consecutive nodes are also adjacent. */
static void absorb_next(block *b)
{
    block *next = b->next;
    b->span += next->span;
    b->next = next->next;
    if (b->next)
        b->next->prev = b;
}

static void release_block(block *b)
{
    b->requested = 0;
    b->data_offset = 0;
    b->alignment = 0;
    if (b->next && b->next->requested == 0)
        absorb_next(b);
    if (b->prev && b->prev->requested == 0)
        absorb_next(b->prev);
}

/* Keep enough space for the allocation and return a usable suffix to the list. */
static void split_tail(block *b, size_t needed)
{
    size_t remainder = b->span - needed;
    block *tail;
    if (remainder < MIN_BLOCK_BYTES)
        return;

    tail = (block *)((unsigned char *)b + needed);
    make_free(tail, remainder, b, b->next);
    if (tail->next)
        tail->next->prev = tail;
    b->span = needed;
    b->next = tail;
    if (tail->next && tail->next->requested == 0)
        absorb_next(tail);
}

/* Validate by walking our nodes, without dereferencing the supplied pointer. */
static block *find_allocation(const void *ptr)
{
    block *b;
    for (b = first_block; b; b = b->next) {
        if (b->requested &&
            (const void *)((unsigned char *)b + b->data_offset) == ptr)
            return b;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t remainder;
    size_t padding;
    size_t usable;

    first_block = NULL;
    if (!pool || !pool_bytes)
        return;
    address = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - address)
        return;
    remainder = (size_t)(address % BASE_ALIGNMENT);
    padding = remainder ? BASE_ALIGNMENT - remainder : 0;
    if (padding > pool_bytes)
        return;
    usable = pool_bytes - padding;
    usable -= usable % BASE_ALIGNMENT;
    if (usable < MIN_BLOCK_BYTES)
        return;

    first_block = (block *)((unsigned char *)pool + padding);
    make_free(first_block, usable, NULL, NULL);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    block *b;

    /* Zero-sized requests have the consistent result NULL. */
    if (!size || !alignment || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGNMENT)
        alignment = BASE_ALIGNMENT;
    if (alignment > UINTPTR_MAX)
        return NULL;

    for (b = first_block; b; b = b->next) {
        uintptr_t start;
        size_t remainder;
        size_t padding;
        size_t offset;
        size_t needed;
        if (b->requested)
            continue;

        start = (uintptr_t)((unsigned char *)b + HEADER_BYTES);
        remainder = (size_t)(start % alignment);
        padding = remainder ? alignment - remainder : 0;
        if (padding > b->span - HEADER_BYTES)
            continue;
        offset = HEADER_BYTES + padding;
        if (size > b->span - offset)
            continue;
        if (!round_size(offset + size, BASE_ALIGNMENT, &needed) ||
            needed > b->span)
            continue;

        /* A large alignment gap can itself remain a usable free block. */
        if (padding >= MIN_BLOCK_BYTES) {
            block *allocated = (block *)((unsigned char *)b + padding);
            make_free(allocated, b->span - padding, b, b->next);
            if (allocated->next)
                allocated->next->prev = allocated;
            b->span = padding;
            b->next = allocated;
            b = allocated;
            offset -= padding;
            needed -= padding;
        }

        b->requested = size;
        b->data_offset = offset;
        b->alignment = alignment;
        split_tail(b, needed);
        return (unsigned char *)b + offset;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(BASE_ALIGNMENT, size);
}

void allocator_free(void *ptr)
{
    block *b;
    if (!ptr)
        return;
    b = find_allocation(ptr);
    if (b)
        release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block *b;
    size_t needed;
    void *replacement;

    if (!ptr)
        return allocator_malloc(new_size);
    b = find_allocation(ptr);
    if (!b)
        return NULL;
    if (!new_size) {
        release_block(b);
        return NULL;
    }
    if (new_size > SIZE_MAX - b->data_offset ||
        !round_size(b->data_offset + new_size, BASE_ALIGNMENT, &needed))
        return NULL;

    if (needed <= b->span) {
        b->requested = new_size;
        split_tail(b, needed);
        return ptr;
    }
    if (b->next && b->next->requested == 0 &&
        needed - b->span <= b->next->span) {
        absorb_next(b);
        b->requested = new_size;
        split_tail(b, needed);
        return ptr;
    }

    /* On failure the original allocation, its alignment, and data are intact. */
    replacement = allocator_aligned_alloc(b->alignment, new_size);
    if (!replacement)
        return NULL;
    memcpy(replacement, ptr,
           b->requested < new_size ? b->requested : new_size);
    release_block(b);
    return replacement;
}
