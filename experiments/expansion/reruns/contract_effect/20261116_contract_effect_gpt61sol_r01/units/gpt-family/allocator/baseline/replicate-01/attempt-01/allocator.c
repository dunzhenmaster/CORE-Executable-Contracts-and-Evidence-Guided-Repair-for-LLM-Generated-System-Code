#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers are copied rather than accessed through typed pool pointers.  This
 * also permits callers to provide a pool declared as an array of bytes. */
typedef struct {
    size_t span;
    size_t requested;
    size_t user_offset;       /* Zero denotes a free block. */
    size_t alignment;
} block_header;

#define BASE_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define HEADER_BYTES \
    ((sizeof(block_header) + BASE_ALIGNMENT - 1) / BASE_ALIGNMENT * BASE_ALIGNMENT)
#define MIN_BLOCK (HEADER_BYTES + BASE_ALIGNMENT)

static unsigned char *pool_base;
static size_t pool_size;

static block_header load_header(size_t offset)
{
    block_header h;
    memcpy(&h, pool_base + offset, sizeof(h));
    return h;
}

static void store_header(size_t offset, const block_header *h)
{
    memcpy(pool_base + offset, h, sizeof(*h));
}

static int round_size(size_t value, size_t *rounded)
{
    size_t remainder = value % BASE_ALIGNMENT;
    size_t extra = remainder ? BASE_ALIGNMENT - remainder : 0;
    if (value > SIZE_MAX - extra)
        return 0;
    *rounded = value + extra;
    return 1;
}

/* Split off a usable tail and combine it with an existing free successor. */
static void trim_block(size_t offset, block_header *h, size_t needed)
{
    size_t remaining = h->span - needed;
    if (remaining >= MIN_BLOCK) {
        size_t next = offset + h->span;
        block_header tail = { remaining, 0, 0, 0 };
        if (next < pool_size) {
            block_header successor = load_header(next);
            if (successor.user_offset == 0)
                tail.span += successor.span;
        }
        h->span = needed;
        store_header(offset + needed, &tail);
    }
    store_header(offset, h);
}

/* Looking up live pointers avoids trusting metadata adjacent to a bad pointer. */
static int find_block(void *ptr, size_t *offset_out, size_t *previous_out,
                      block_header *header_out)
{
    size_t offset = 0;
    size_t previous = SIZE_MAX;
    uintptr_t address = (uintptr_t)ptr;
    if (!ptr || !pool_base || address < (uintptr_t)pool_base ||
        address - (uintptr_t)pool_base >= pool_size)
        return 0;
    while (offset < pool_size) {
        block_header h = load_header(offset);
        if (h.user_offset != 0 &&
            address == (uintptr_t)(pool_base + offset + h.user_offset)) {
            *offset_out = offset;
            *previous_out = previous;
            *header_out = h;
            return 1;
        }
        previous = offset;
        offset += h.span;
    }
    return 0;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t remainder, padding;
    pool_base = NULL;
    pool_size = 0;
    if (!pool)
        return;
    address = (uintptr_t)pool;
    remainder = address % BASE_ALIGNMENT;
    padding = remainder ? BASE_ALIGNMENT - remainder : 0;
    if (padding > pool_bytes || pool_bytes > UINTPTR_MAX - address)
        return;
    pool_bytes -= padding;
    pool_bytes -= pool_bytes % BASE_ALIGNMENT;
    if (pool_bytes < MIN_BLOCK)
        return;
    pool_base = (unsigned char *)pool + padding;
    pool_size = pool_bytes;
    {
        block_header first = { pool_size, 0, 0, 0 };
        store_header(0, &first);
    }
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t offset = 0;
    if (!pool_base || size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGNMENT)
        alignment = BASE_ALIGNMENT;
    while (offset < pool_size) {
        block_header h = load_header(offset);
        if (h.user_offset == 0) {
            uintptr_t start = (uintptr_t)(pool_base + offset + HEADER_BYTES);
            size_t remainder = start % alignment;
            size_t padding = remainder ? alignment - remainder : 0;
            size_t user_offset, needed;
            if (padding <= h.span - HEADER_BYTES) {
                user_offset = HEADER_BYTES + padding;
                if (size <= h.span - user_offset &&
                    round_size(user_offset + size, &needed) && needed <= h.span) {
                    h.user_offset = user_offset;
                    h.requested = size;
                    h.alignment = alignment;
                    trim_block(offset, &h, needed);
                    return pool_base + offset + user_offset;
                }
            }
        }
        offset += h.span;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(BASE_ALIGNMENT, size);
}

void allocator_free(void *ptr)
{
    size_t offset, previous, next;
    block_header h;
    if (!find_block(ptr, &offset, &previous, &h))
        return;
    h.user_offset = 0;
    h.requested = 0;
    h.alignment = 0;
    next = offset + h.span;
    if (next < pool_size) {
        block_header successor = load_header(next);
        if (successor.user_offset == 0)
            h.span += successor.span;
    }
    if (previous != SIZE_MAX) {
        block_header predecessor = load_header(previous);
        if (predecessor.user_offset == 0) {
            predecessor.span += h.span;
            store_header(previous, &predecessor);
            return;
        }
    }
    store_header(offset, &h);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t offset, previous, needed, next;
    block_header h;
    void *replacement;
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!find_block(ptr, &offset, &previous, &h))
        return NULL;
    if (new_size > SIZE_MAX - h.user_offset ||
        !round_size(h.user_offset + new_size, &needed))
        return NULL;
    if (needed <= h.span) {
        h.requested = new_size;
        trim_block(offset, &h, needed);
        return ptr;
    }
    next = offset + h.span;
    if (next < pool_size) {
        block_header successor = load_header(next);
        if (successor.user_offset == 0 && needed <= h.span + successor.span) {
            h.span += successor.span;
            h.requested = new_size;
            trim_block(offset, &h, needed);
            return ptr;
        }
    }
    replacement = allocator_aligned_alloc(h.alignment, new_size);
    if (!replacement)
        return NULL;
    memcpy(replacement, ptr, h.requested < new_size ? h.requested : new_size);
    allocator_free(ptr);
    return replacement;
}
