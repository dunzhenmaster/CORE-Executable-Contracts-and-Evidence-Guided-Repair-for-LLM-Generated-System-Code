#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Every extent starts on a max_align_t boundary and includes its header. */
typedef struct block block;
struct block {
    size_t span;
    size_t requested;
    size_t offset;
    size_t alignment;
    int available;
    block *previous;
    block *next;
};

#define BASE_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define HEADER_SIZE (((sizeof(block) + BASE_ALIGNMENT - 1) / BASE_ALIGNMENT) * BASE_ALIGNMENT)

static block *first;

static void initialize_block(block *b, size_t span, block *previous,
                             block *next)
{
    b->span = span;
    b->requested = 0;
    b->offset = 0;
    b->alignment = BASE_ALIGNMENT;
    b->available = 1;
    b->previous = previous;
    b->next = next;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t padding;
    size_t usable;

    first = NULL;
    if (pool == NULL || pool_bytes == 0)
        return;
    address = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - address)
        return;
    padding = (BASE_ALIGNMENT - address % BASE_ALIGNMENT) % BASE_ALIGNMENT;
    if (padding > pool_bytes)
        return;
    usable = pool_bytes - padding;
    usable -= usable % BASE_ALIGNMENT;
    if (usable < HEADER_SIZE + BASE_ALIGNMENT)
        return;
    first = (block *)((unsigned char *)pool + padding);
    initialize_block(first, usable, NULL, NULL);
}

static void merge_successor(block *b)
{
    block *next = b->next;
    if (next == NULL || !next->available)
        return;
    b->span += next->span;
    b->next = next->next;
    if (b->next != NULL)
        b->next->previous = b;
}

/* Leave enough space for a useful, properly aligned free extent. */
static void split_block(block *b, size_t used)
{
    block *remainder;
    if (b->span - used < HEADER_SIZE + BASE_ALIGNMENT)
        return;
    remainder = (block *)((unsigned char *)b + used);
    initialize_block(remainder, b->span - used, b, b->next);
    if (remainder->next != NULL)
        remainder->next->previous = remainder;
    b->next = remainder;
    b->span = used;
    merge_successor(remainder);
}

static int extent_size(size_t offset, size_t size, size_t *result)
{
    size_t total;
    size_t padding;
    if (size > SIZE_MAX - offset)
        return 0;
    total = offset + size;
    padding = (BASE_ALIGNMENT - total % BASE_ALIGNMENT) % BASE_ALIGNMENT;
    if (padding > SIZE_MAX - total)
        return 0;
    *result = total + padding;
    return 1;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    block *b;
    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGNMENT)
        alignment = BASE_ALIGNMENT;

    for (b = first; b != NULL; b = b->next) {
        uintptr_t start;
        size_t padding;
        size_t offset;
        size_t used;
        if (!b->available)
            continue;
        start = (uintptr_t)((unsigned char *)b + HEADER_SIZE);
        padding = (alignment - start % alignment) % alignment;
        if (padding > SIZE_MAX - HEADER_SIZE)
            continue;
        offset = HEADER_SIZE + padding;
        if (!extent_size(offset, size, &used) || used > b->span)
            continue;
        split_block(b, used);
        b->available = 0;
        b->requested = size;
        b->offset = offset;
        b->alignment = alignment;
        return (unsigned char *)b + offset;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(BASE_ALIGNMENT, size);
}

/* Look up exact live allocation addresses, without dereferencing caller data. */
static block *find_block(void *ptr)
{
    block *b;
    for (b = first; b != NULL; b = b->next) {
        if (!b->available && (unsigned char *)b + b->offset == ptr)
            return b;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    block *b;
    if (ptr == NULL)
        return;
    b = find_block(ptr);
    if (b == NULL)
        return;
    b->available = 1;
    b->requested = 0;
    b->offset = 0;
    merge_successor(b);
    if (b->previous != NULL && b->previous->available)
        merge_successor(b->previous);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block *b;
    size_t used;
    void *replacement;
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    b = find_block(ptr);
    if (b == NULL || !extent_size(b->offset, new_size, &used))
        return NULL;
    if (used <= b->span) {
        split_block(b, used);
        b->requested = new_size;
        return ptr;
    }
    if (b->next != NULL && b->next->available &&
        used - b->span <= b->next->span) {
        merge_successor(b);
        split_block(b, used);
        b->requested = new_size;
        return ptr;
    }
    replacement = allocator_aligned_alloc(b->alignment, new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, b->requested);
    allocator_free(ptr);
    return replacement;
}
