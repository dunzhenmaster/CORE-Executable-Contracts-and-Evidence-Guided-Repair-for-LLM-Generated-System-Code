#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers are copied rather than dereferenced in the pool.  This permits both
 * unaligned caller pools and headers immediately after odd-sized payloads. */
typedef struct {
    size_t span;             /* Total bytes, including this header. */
    size_t prev;
    size_t next;
    size_t data_offset;      /* Offset from this header to the returned pointer. */
    size_t used;             /* Requested size, or zero for a free block. */
} Block;

#define NO_BLOCK SIZE_MAX

static unsigned char *arena;
static size_t arena_size;
static size_t first = NO_BLOCK;

static Block load_block(size_t offset)
{
    Block block;
    memcpy(&block, arena + offset, sizeof block);
    return block;
}

static void store_block(size_t offset, const Block *block)
{
    memcpy(arena + offset, block, sizeof *block);
}

/* Combine a block and its free successor.  The caller has checked that the
 * successor exists and is free; all sums remain within the original pool. */
static void absorb_next(size_t offset, Block *block)
{
    Block next = load_block(block->next);
    block->span += next.span;
    block->next = next.next;
    if (block->next != NO_BLOCK) {
        Block successor = load_block(block->next);
        successor.prev = offset;
        store_block(block->next, &successor);
    }
    store_block(offset, block);
}

/* Return any sufficiently large unused suffix to the free list. */
static void split_tail(size_t offset, Block *block, size_t occupied)
{
    size_t spare = block->span - occupied;
    if (spare > sizeof(Block)) {
        size_t tail_offset = offset + occupied;
        Block tail = {spare, offset, block->next, 0, 0};
        if (tail.next != NO_BLOCK) {
            Block successor = load_block(tail.next);
            successor.prev = tail_offset;
            store_block(tail.next, &successor);
        }
        block->span = occupied;
        block->next = tail_offset;
        store_block(tail_offset, &tail);
        if (tail.next != NO_BLOCK) {
            Block successor = load_block(tail.next);
            if (successor.used == 0)
                absorb_next(tail_offset, &tail);
        }
    }
    store_block(offset, block);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    arena = NULL;
    arena_size = 0;
    first = NO_BLOCK;
    if (pool == NULL || pool_bytes <= sizeof(Block))
        return;
    if (pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;
    arena = (unsigned char *)pool;
    arena_size = pool_bytes;
    first = 0;
    {
        Block initial = {pool_bytes, NO_BLOCK, NO_BLOCK, 0, 0};
        store_block(0, &initial);
    }
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t offset;
    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0 || size > arena_size)
        return NULL;

    for (offset = first; offset != NO_BLOCK; ) {
        Block block = load_block(offset);
        if (block.used == 0) {
            uintptr_t address = (uintptr_t)(arena + offset + sizeof(Block));
            size_t remainder = (size_t)(address % alignment);
            size_t padding = remainder == 0 ? 0 : alignment - remainder;
            size_t capacity = block.span - sizeof(Block);
            if (padding <= capacity && size <= capacity - padding) {
                block.data_offset = sizeof(Block) + padding;
                block.used = size;
                split_tail(offset, &block, block.data_offset + size);
                return arena + offset + block.data_offset;
            }
        }
        offset = block.next;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

/* Only live returned pointers are recognized.  No memory before an arbitrary
 * pointer is inspected, and stale pointers outside the current pool are ignored. */
static size_t find_block(const void *ptr)
{
    size_t offset;
    for (offset = first; offset != NO_BLOCK; ) {
        Block block = load_block(offset);
        if (block.used != 0 && arena + offset + block.data_offset == ptr)
            return offset;
        offset = block.next;
    }
    return NO_BLOCK;
}

void allocator_free(void *ptr)
{
    size_t offset;
    Block block;
    if (ptr == NULL)
        return;
    offset = find_block(ptr);
    if (offset == NO_BLOCK)
        return;
    block = load_block(offset);
    block.used = 0;
    block.data_offset = 0;
    store_block(offset, &block);
    if (block.next != NO_BLOCK) {
        Block next = load_block(block.next);
        if (next.used == 0)
            absorb_next(offset, &block);
    }
    if (block.prev != NO_BLOCK) {
        size_t previous_offset = block.prev;
        Block previous = load_block(previous_offset);
        if (previous.used == 0)
            absorb_next(previous_offset, &previous);
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t offset;
    Block block;
    void *replacement;
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    offset = find_block(ptr);
    if (offset == NO_BLOCK)
        return NULL;
    block = load_block(offset);
    if (new_size <= block.span - block.data_offset) {
        block.used = new_size;
        split_tail(offset, &block, block.data_offset + new_size);
        return ptr;
    }
    if (block.next != NO_BLOCK) {
        Block next = load_block(block.next);
        if (next.used == 0 &&
            new_size <= block.span - block.data_offset + next.span) {
            absorb_next(offset, &block);
            block.used = new_size;
            split_tail(offset, &block, block.data_offset + new_size);
            return ptr;
        }
    }
    replacement = allocator_malloc(new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, block.used);
    allocator_free(ptr);
    return replacement;
}
