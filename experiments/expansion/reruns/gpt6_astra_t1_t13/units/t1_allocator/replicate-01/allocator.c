#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Blocks cover the managed region in address order. A zero payload offset
 * marks a free block. Metadata is copied rather than accessed through a
 * cast, so a caller's byte array is a valid backing store. */
typedef struct Block {
    size_t span;
    size_t payload;
    size_t requested;
    size_t alignment;
} Block;

#define BASE_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define HEADER_BYTES \
    (((sizeof(Block) + BASE_ALIGNMENT - 1) / BASE_ALIGNMENT) * BASE_ALIGNMENT)
#define MIN_BLOCK (HEADER_BYTES + BASE_ALIGNMENT)
#define NO_BLOCK SIZE_MAX

static unsigned char *arena;
static size_t arena_bytes;

static Block read_block(size_t position)
{
    Block block;
    memcpy(&block, arena + position, sizeof(block));
    return block;
}

static void write_block(size_t position, const Block *block)
{
    memcpy(arena + position, block, sizeof(*block));
}

/* Callers bound value by an existing, BASE_ALIGNMENT-aligned block span. */
static size_t round_span(size_t value)
{
    size_t remainder = value % BASE_ALIGNMENT;
    if (remainder != 0)
        value += BASE_ALIGNMENT - remainder;
    return value;
}

/* This only computes the merged header. It does not change the arena,
 * allowing realloc to check available space without modifying a live block. */
static Block merge_forward(size_t position, Block block)
{
    while (block.span < arena_bytes - position) {
        Block next = read_block(position + block.span);
        if (next.payload != 0)
            break;
        block.span += next.span;
    }
    return block;
}

static void commit_block(size_t position, Block block, size_t needed)
{
    size_t remainder = block.span - needed;
    if (remainder >= MIN_BLOCK) {
        Block tail;
        tail.span = remainder;
        tail.payload = 0;
        tail.requested = 0;
        tail.alignment = BASE_ALIGNMENT;
        tail = merge_forward(position + needed, tail);
        write_block(position + needed, &tail);
        block.span = needed;
    }
    write_block(position, &block);
}

/* An exact match also makes NULL, foreign pointers and repeated frees benign.
 * No memory is read through the pointer supplied by the caller. */
static size_t find_block(void *pointer, size_t *previous, Block *result)
{
    size_t position = 0;
    size_t before = NO_BLOCK;
    while (position < arena_bytes) {
        Block block = read_block(position);
        if (block.payload != 0 &&
            (void *)(arena + position + block.payload) == pointer) {
            if (previous != NULL)
                *previous = before;
            *result = block;
            return position;
        }
        before = position;
        position += block.span;
    }
    return NO_BLOCK;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address;
    size_t prefix;
    size_t available;
    Block initial;

    arena = NULL;
    arena_bytes = 0;
    if (pool == NULL || pool_bytes == 0)
        return;

    address = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - address)
        return;

    prefix = (size_t)(address % BASE_ALIGNMENT);
    if (prefix != 0)
        prefix = BASE_ALIGNMENT - prefix;
    if (prefix > pool_bytes)
        return;

    available = pool_bytes - prefix;
    available -= available % BASE_ALIGNMENT;
    if (available < MIN_BLOCK)
        return;

    arena = (unsigned char *)pool + prefix;
    arena_bytes = available;
    initial.span = available;
    initial.payload = 0;
    initial.requested = 0;
    initial.alignment = BASE_ALIGNMENT;
    write_block(0, &initial);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t position = 0;

    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGNMENT)
        alignment = BASE_ALIGNMENT;

    while (position < arena_bytes) {
        Block block = read_block(position);
        if (block.payload == 0) {
            uintptr_t start = (uintptr_t)(arena + position + HEADER_BYTES);
            size_t padding = (size_t)(start % alignment);
            size_t payload;

            if (padding != 0)
                padding = alignment - padding;
            if (padding <= block.span - HEADER_BYTES) {
                payload = HEADER_BYTES + padding;
                if (size <= block.span - payload) {
                    size_t needed = round_span(payload + size);
                    block.payload = payload;
                    block.requested = size;
                    block.alignment = alignment;
                    commit_block(position, block, needed);
                    return arena + position + payload;
                }
            }
        }
        position += block.span;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(BASE_ALIGNMENT, size);
}

void allocator_free(void *pointer)
{
    size_t previous;
    size_t position;
    Block block;

    if (pointer == NULL)
        return;
    position = find_block(pointer, &previous, &block);
    if (position == NO_BLOCK)
        return;

    block.payload = 0;
    block.requested = 0;
    block.alignment = BASE_ALIGNMENT;
    block = merge_forward(position, block);

    if (previous != NO_BLOCK) {
        Block before = read_block(previous);
        if (before.payload == 0) {
            before.span += block.span;
            write_block(previous, &before);
            return;
        }
    }
    write_block(position, &block);
}

void *allocator_realloc(void *pointer, size_t new_size)
{
    size_t position;
    Block block;
    Block expanded;
    void *replacement;
    size_t copy_bytes;

    if (pointer == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(pointer);
        return NULL;
    }

    position = find_block(pointer, NULL, &block);
    if (position == NO_BLOCK)
        return NULL;

    if (new_size <= block.span - block.payload) {
        block.requested = new_size;
        commit_block(position, block, round_span(block.payload + new_size));
        return pointer;
    }

    expanded = merge_forward(position, block);
    if (new_size <= expanded.span - expanded.payload) {
        expanded.requested = new_size;
        commit_block(position, expanded,
                     round_span(expanded.payload + new_size));
        return pointer;
    }

    /* Preserve over-alignment when moving an aligned allocation. A failed
     * allocation leaves both the contents and ownership of the old block. */
    replacement = allocator_aligned_alloc(block.alignment, new_size);
    if (replacement == NULL)
        return NULL;
    copy_bytes = block.requested < new_size ? block.requested : new_size;
    memcpy(replacement, pointer, copy_bytes);
    allocator_free(pointer);
    return replacement;
}
