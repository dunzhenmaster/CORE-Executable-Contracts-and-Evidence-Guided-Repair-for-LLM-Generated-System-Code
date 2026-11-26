#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Blocks form an address-ordered list.  Their extents include the header. */
typedef struct block block;
struct block {
    size_t extent;
    size_t requested;
    size_t alignment;
    void *payload;                 /* NULL denotes an available block. */
    block *prev;
    block *next;
};

#define BASE_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define HEADER_SIZE \
    (((sizeof(block) + BASE_ALIGNMENT - 1) / BASE_ALIGNMENT) * BASE_ALIGNMENT)

static block *first_block;

static void initialize_block(block *b, size_t extent, block *prev, block *next)
{
    b->extent = extent;
    b->requested = 0;
    b->alignment = BASE_ALIGNMENT;
    b->payload = NULL;
    b->prev = prev;
    b->next = next;
}

/* All callers ensure that the two blocks are adjacent and available. */
static void join_next(block *b)
{
    block *next = b->next;
    b->extent += next->extent;
    b->next = next->next;
    if (b->next != NULL)
        b->next->prev = b;
}

/* Retain 'extent' bytes, returning any useful tail to the free list. */
static void split_tail(block *b, size_t extent)
{
    size_t remainder = b->extent - extent;
    block *tail;

    if (remainder < HEADER_SIZE + BASE_ALIGNMENT)
        return;
    tail = (block *)((unsigned char *)b + extent);
    initialize_block(tail, remainder, b, b->next);
    if (tail->next != NULL)
        tail->next->prev = tail;
    b->next = tail;
    b->extent = extent;
    while (tail->next != NULL && tail->next->payload == NULL)
        join_next(tail);
}

static block *find_allocation(void *ptr)
{
    block *b;
    if (ptr == NULL)
        return NULL;
    for (b = first_block; b != NULL; b = b->next) {
        if (b->payload == ptr)
            return b;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t padding;
    size_t usable;

    first_block = NULL;
    if (pool == NULL)
        return;
    address = (uintptr_t)pool;
    /* Reject an address range that would wrap the address space. */
    if (pool_bytes > UINTPTR_MAX - address)
        return;
    padding = (BASE_ALIGNMENT - address % BASE_ALIGNMENT) % BASE_ALIGNMENT;
    if (padding > pool_bytes)
        return;
    usable = pool_bytes - padding;
    usable -= usable % BASE_ALIGNMENT;
    if (usable < HEADER_SIZE + BASE_ALIGNMENT)
        return;
    first_block = (block *)((unsigned char *)pool + padding);
    initialize_block(first_block, usable, NULL, NULL);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    block *b;

    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGNMENT)
        alignment = BASE_ALIGNMENT;

    for (b = first_block; b != NULL; b = b->next) {
        unsigned char *start;
        size_t padding;
        size_t available;
        size_t needed;
        size_t rounding;

        if (b->payload != NULL)
            continue;
        start = (unsigned char *)b + HEADER_SIZE;
        padding = (alignment - (uintptr_t)start % alignment) % alignment;
        available = b->extent - HEADER_SIZE;
        if (padding > available || size > available - padding)
            continue;
        needed = HEADER_SIZE + padding + size;
        rounding = (BASE_ALIGNMENT - needed % BASE_ALIGNMENT) % BASE_ALIGNMENT;
        /* Extents are multiples of BASE_ALIGNMENT, so this cannot overflow. */
        needed += rounding;
        split_tail(b, needed);
        b->requested = size;
        b->alignment = alignment;
        b->payload = start + padding;
        return b->payload;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(BASE_ALIGNMENT, size);
}

void allocator_free(void *ptr)
{
    block *b = find_allocation(ptr);
    if (b == NULL)
        return;
    b->payload = NULL;
    b->requested = 0;
    b->alignment = BASE_ALIGNMENT;
    while (b->next != NULL && b->next->payload == NULL)
        join_next(b);
    if (b->prev != NULL && b->prev->payload == NULL)
        join_next(b->prev);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block *b;
    size_t offset;
    size_t needed;
    size_t rounding;
    size_t combined;
    void *replacement;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    b = find_allocation(ptr);
    if (b == NULL)
        return NULL;
    offset = (size_t)((unsigned char *)ptr - (unsigned char *)b);
    if (new_size > SIZE_MAX - offset)
        return NULL;
    needed = offset + new_size;
    rounding = (BASE_ALIGNMENT - needed % BASE_ALIGNMENT) % BASE_ALIGNMENT;
    if (rounding > SIZE_MAX - needed)
        return NULL;
    needed += rounding;

    if (needed <= b->extent) {
        split_tail(b, needed);
        b->requested = new_size;
        return ptr;
    }

    combined = b->extent;
    if (b->next != NULL && b->next->payload == NULL)
        combined += b->next->extent;
    if (needed <= combined) {
        join_next(b);
        split_tail(b, needed);
        b->requested = new_size;
        return ptr;
    }

    replacement = allocator_aligned_alloc(b->alignment, new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, b->requested < new_size ? b->requested : new_size);
    allocator_free(ptr);
    return replacement;
}
