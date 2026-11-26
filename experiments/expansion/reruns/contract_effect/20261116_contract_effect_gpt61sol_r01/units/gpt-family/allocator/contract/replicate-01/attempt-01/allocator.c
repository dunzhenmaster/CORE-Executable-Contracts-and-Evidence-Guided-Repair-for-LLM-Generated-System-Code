#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* All metadata is fixed static storage.  Only live allocations are recorded;
 * every gap between them is free, so freeing adjacent blocks automatically
 * coalesces their space without requiring extra records for free fragments. */
#define RECORD_COUNT 131072u
#define NO_RECORD ((size_t)-1)

typedef struct {
    size_t offset;
    size_t size;
    size_t alignment;
    size_t next;
} Record;

static Record records[RECORD_COUNT];
static unsigned char *arena;
static size_t arena_size;
static size_t first;
static size_t recycled;
static size_t unused;

void allocator_init(void *pool, size_t pool_bytes)
{
    arena = (unsigned char *)pool;
    arena_size = pool == NULL ? 0 : pool_bytes;
    first = NO_RECORD;
    recycled = NO_RECORD;
    unused = 0;
}

/* Calculate a placement using subtraction, avoiding overflow for oversized
 * requests or very large alignments.  No pool bytes are read or written. */
static int fit_gap(size_t begin, size_t end, size_t alignment, size_t size,
                   size_t *placement)
{
    size_t residue, padding;
    uintptr_t address;
    if (size > end - begin)
        return 0;
    address = (uintptr_t)(arena + begin);
    residue = address % alignment;
    padding = residue == 0 ? 0 : alignment - residue;
    if (padding > end - begin - size)
        return 0;
    *placement = begin + padding;
    return 1;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t current, previous, begin, placement = 0, slot;
    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0 || size > arena_size)
        return NULL;
    if (recycled == NO_RECORD && unused == RECORD_COUNT)
        return NULL;

    current = first;
    previous = NO_RECORD;
    begin = 0;
    for (;;) {
        size_t end = current == NO_RECORD ? arena_size : records[current].offset;
        if (fit_gap(begin, end, alignment, size, &placement))
            break;
        if (current == NO_RECORD)
            return NULL;
        begin = records[current].offset + records[current].size;
        previous = current;
        current = records[current].next;
    }

    if (recycled != NO_RECORD) {
        slot = recycled;
        recycled = records[slot].next;
    } else {
        slot = unused++;
    }
    records[slot].offset = placement;
    records[slot].size = size;
    records[slot].alignment = alignment;
    records[slot].next = current;
    if (previous == NO_RECORD)
        first = slot;
    else
        records[previous].next = slot;
    return arena + placement;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

static size_t find_record(void *ptr, size_t *previous_out)
{
    size_t previous = NO_RECORD;
    size_t current = first;
    while (current != NO_RECORD) {
        if ((void *)(arena + records[current].offset) == ptr) {
            *previous_out = previous;
            return current;
        }
        previous = current;
        current = records[current].next;
    }
    return NO_RECORD;
}

static void release_record(size_t current, size_t previous)
{
    if (previous == NO_RECORD)
        first = records[current].next;
    else
        records[previous].next = records[current].next;
    records[current].next = recycled;
    recycled = current;
}

void allocator_free(void *ptr)
{
    size_t current, previous;
    if (ptr == NULL)
        return;
    current = find_record(ptr, &previous);
    if (current != NO_RECORD)
        release_record(current, previous);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t current, previous, next, end;
    void *replacement;
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    current = find_record(ptr, &previous);
    if (current == NO_RECORD)
        return NULL;

    next = records[current].next;
    end = next == NO_RECORD ? arena_size : records[next].offset;
    if (new_size <= end - records[current].offset) {
        records[current].size = new_size;
        return ptr;
    }

    /* Allocate before changing the old record, ensuring failure leaves it
     * unchanged and both byte ranges remain disjoint during the copy. */
    replacement = allocator_aligned_alloc(records[current].alignment, new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, records[current].size);
    /* Allocation may have changed the old record's predecessor. */
    allocator_free(ptr);
    return replacement;
}
