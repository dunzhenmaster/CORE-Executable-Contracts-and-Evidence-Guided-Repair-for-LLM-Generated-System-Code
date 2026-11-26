#include "allocator.h"

#include <stdint.h>

/* Every block begins on a max_align_t boundary.  Its span includes its
 * header and any alignment padding before the caller's bytes. */
typedef union allocator_block allocator_block;
union allocator_block {
    max_align_t force_alignment;
    struct {
        size_t span;
        size_t requested;
        size_t offset;
        size_t alignment;
        allocator_block *next;
        int used;
    } data;
};

static allocator_block *first_block;

static void merge_right(allocator_block *block)
{
    while (block->data.next && !block->data.next->data.used) {
        allocator_block *next = block->data.next;
        block->data.span += next->data.span;
        block->data.next = next->data.next;
    }
}

/* The caller has already checked that needed fits and is header-aligned. */
static void split_tail(allocator_block *block, size_t needed)
{
    size_t remainder = block->data.span - needed;
    allocator_block *tail;

    if (remainder < sizeof(allocator_block) + _Alignof(max_align_t))
        return;
    tail = (allocator_block *)((unsigned char *)block + needed);
    tail->data.span = remainder;
    tail->data.requested = 0;
    tail->data.offset = 0;
    tail->data.alignment = 0;
    tail->data.next = block->data.next;
    tail->data.used = 0;
    block->data.next = tail;
    block->data.span = needed;
    merge_right(tail);
}

static int round_span(size_t bytes, size_t *rounded)
{
    size_t unit = _Alignof(max_align_t);
    size_t extra = bytes % unit;
    if (extra != 0)
        extra = unit - extra;
    if (bytes > SIZE_MAX - extra)
        return 0;
    *rounded = bytes + extra;
    return 1;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t padding;
    size_t unit = _Alignof(max_align_t);
    size_t usable;

    first_block = NULL;
    if (!pool || pool_bytes == 0)
        return;
    address = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - address)
        return;
    padding = address % unit;
    if (padding != 0)
        padding = unit - padding;
    if (padding > pool_bytes)
        return;
    usable = pool_bytes - padding;
    usable -= usable % unit;
    if (usable < sizeof(allocator_block) + unit)
        return;

    first_block = (allocator_block *)((unsigned char *)pool + padding);
    first_block->data.span = usable;
    first_block->data.requested = 0;
    first_block->data.offset = 0;
    first_block->data.alignment = 0;
    first_block->data.next = NULL;
    first_block->data.used = 0;
}

static void *allocate(size_t alignment, size_t size)
{
    allocator_block *block;
    if (size == 0)
        return NULL;

    for (block = first_block; block; block = block->data.next) {
        size_t padding, offset, needed;
        uintptr_t payload;
        size_t available;

        if (block->data.used)
            continue;
        payload = (uintptr_t)(block + 1);
        padding = payload % alignment;
        if (padding != 0)
            padding = alignment - padding;
        available = block->data.span - sizeof(allocator_block);
        if (padding > available || size > available - padding)
            continue;
        offset = sizeof(allocator_block) + padding;
        if (!round_span(offset + size, &needed) || needed > block->data.span)
            continue;

        split_tail(block, needed);
        block->data.used = 1;
        block->data.requested = size;
        block->data.offset = offset;
        block->data.alignment = alignment;
        return (unsigned char *)block + offset;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocate(_Alignof(max_align_t), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (size % alignment != 0)
        return NULL;
    /* Small alignments are satisfied by the normal allocation alignment. */
    if (alignment < _Alignof(max_align_t))
        alignment = _Alignof(max_align_t);
    return allocate(alignment, size);
}

static allocator_block *find_block(void *ptr, allocator_block **previous)
{
    allocator_block *block;
    allocator_block *prior = NULL;
    for (block = first_block; block; block = block->data.next) {
        if (block->data.used &&
            (void *)((unsigned char *)block + block->data.offset) == ptr) {
            if (previous)
                *previous = prior;
            return block;
        }
        prior = block;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    allocator_block *block, *previous;
    if (!ptr)
        return;
    block = find_block(ptr, &previous);
    if (!block)
        return;
    block->data.used = 0;
    block->data.requested = 0;
    block->data.offset = 0;
    block->data.alignment = 0;
    merge_right(block);
    if (previous && !previous->data.used)
        merge_right(previous);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    allocator_block *block;
    size_t needed, count, i;
    void *replacement;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    block = find_block(ptr, NULL);
    if (!block)
        return NULL;
    if (new_size > SIZE_MAX - block->data.offset ||
        !round_span(block->data.offset + new_size, &needed))
        return NULL;

    if (needed <= block->data.span) {
        split_tail(block, needed);
        block->data.requested = new_size;
        return ptr;
    }
    if (block->data.next && !block->data.next->data.used &&
        needed <= block->data.span + block->data.next->data.span) {
        merge_right(block);
        split_tail(block, needed);
        block->data.requested = new_size;
        return ptr;
    }

    replacement = allocate(block->data.alignment, new_size);
    if (!replacement)
        return NULL;
    count = block->data.requested;
    if (count > new_size)
        count = new_size;
    for (i = 0; i < count; ++i)
        ((unsigned char *)replacement)[i] = ((unsigned char *)ptr)[i];
    allocator_free(ptr);
    return replacement;
}
