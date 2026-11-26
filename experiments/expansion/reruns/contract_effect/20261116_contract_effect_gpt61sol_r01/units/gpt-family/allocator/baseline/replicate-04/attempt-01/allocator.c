#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Every list entry describes a contiguous part of the caller's pool.
 * Headers are naturally aligned, and span includes the header itself. */
typedef union block Block;
union block {
    struct {
        size_t span;
        size_t requested; /* Zero denotes a free block. */
        size_t offset;    /* User pointer's offset from this header. */
        size_t alignment;
        Block *prev;
        Block *next;
    } d;
    max_align_t force_alignment;
};

static Block *first;

static void initialize_block(Block *b, size_t span, Block *prev, Block *next)
{
    b->d.span = span;
    b->d.requested = 0;
    b->d.offset = 0;
    b->d.alignment = 0;
    b->d.prev = prev;
    b->d.next = next;
}

/* The caller only joins adjacent free blocks, or a live block with its
 * free successor. All spans are bounded by the original pool size. */
static void join_next(Block *b)
{
    Block *next = b->d.next;
    b->d.span += next->d.span;
    b->d.next = next->d.next;
    if (b->d.next != NULL)
        b->d.next->d.prev = b;
}

/* Return a sufficiently large unused suffix to the block list. */
static void split_tail(Block *b, size_t consumed)
{
    const size_t alignment = _Alignof(Block);
    size_t remaining = b->d.span - consumed;
    size_t padding = (alignment - consumed % alignment) % alignment;
    Block *tail;
    Block *next;
    size_t split;

    if (padding > remaining || remaining - padding <= sizeof(Block))
        return;
    split = consumed + padding;
    next = b->d.next;
    tail = (Block *)((unsigned char *)b + split);
    initialize_block(tail, b->d.span - split, b, next);
    if (next != NULL)
        next->d.prev = tail;
    b->d.next = tail;
    b->d.span = split;
    if (tail->d.next != NULL && tail->d.next->d.requested == 0)
        join_next(tail);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t padding;
    const size_t alignment = _Alignof(Block);

    first = NULL;
    if (pool == NULL || pool_bytes == 0)
        return;
    address = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - address)
        return;
    padding = (alignment - address % alignment) % alignment;
    if (padding > pool_bytes || pool_bytes - padding <= sizeof(Block))
        return;
    first = (Block *)((unsigned char *)pool + padding);
    initialize_block(first, pool_bytes - padding, NULL, NULL);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    Block *b;

    /* Accept power-of-two alignments, including small alignments; unlike
     * some library interfaces, no size-multiple restriction is necessary. */
    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;

    for (b = first; b != NULL; b = b->d.next) {
        size_t capacity;
        size_t padding;
        size_t offset;
        uintptr_t address;
        if (b->d.requested != 0)
            continue;
        capacity = b->d.span - sizeof(Block);
        address = (uintptr_t)((unsigned char *)b + sizeof(Block));
        padding = (size_t)((alignment - (address & (alignment - 1)))
                           & (alignment - 1));
        if (padding > capacity || size > capacity - padding)
            continue;
        offset = sizeof(Block) + padding;
        split_tail(b, offset + size);
        b->d.requested = size;
        b->d.offset = offset;
        b->d.alignment = alignment;
        return (unsigned char *)b + offset;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(_Alignof(max_align_t), size);
}

/* Looking up an exact live user pointer also makes null, double, and
 * foreign frees harmless without reading memory outside the pool. */
static Block *find_block(void *ptr)
{
    Block *b;
    if (ptr == NULL)
        return NULL;
    for (b = first; b != NULL; b = b->d.next) {
        if (b->d.requested != 0 &&
            (void *)((unsigned char *)b + b->d.offset) == ptr)
            return b;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    Block *b = find_block(ptr);
    if (b == NULL)
        return;
    b->d.requested = 0;
    b->d.offset = 0;
    b->d.alignment = 0;
    if (b->d.next != NULL && b->d.next->d.requested == 0)
        join_next(b);
    if (b->d.prev != NULL && b->d.prev->d.requested == 0)
        join_next(b->d.prev);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    void *replacement;
    size_t old_size;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    b = find_block(ptr);
    if (b == NULL)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    if (new_size <= b->d.span - b->d.offset) {
        b->d.requested = new_size;
        split_tail(b, b->d.offset + new_size);
        return ptr;
    }

    if (b->d.next != NULL && b->d.next->d.requested == 0 &&
        new_size <= b->d.span + b->d.next->d.span - b->d.offset) {
        join_next(b);
        b->d.requested = new_size;
        split_tail(b, b->d.offset + new_size);
        return ptr;
    }

    old_size = b->d.requested;
    replacement = allocator_aligned_alloc(b->d.alignment, new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, old_size);
    allocator_free(ptr);
    return replacement;
}
