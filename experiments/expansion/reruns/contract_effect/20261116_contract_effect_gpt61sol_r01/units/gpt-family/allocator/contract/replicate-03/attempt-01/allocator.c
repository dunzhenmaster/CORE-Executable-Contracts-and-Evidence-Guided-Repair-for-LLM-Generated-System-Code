#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers are copied rather than dereferenced: neither the caller's pool nor
 * a header following an odd-sized allocation needs to be naturally aligned. */
typedef struct {
    size_t span;
    size_t requested;             /* Zero denotes a free physical block. */
    size_t user_offset;
    size_t alignment;
} Block;

static unsigned char *arena;
static size_t arena_bytes;

static Block load_block(size_t offset)
{
    Block block;
    memcpy(&block, arena + offset, sizeof block);
    return block;
}

static void store_block(size_t offset, Block block)
{
    memcpy(arena + offset, &block, sizeof block);
}

static Block free_block(size_t span)
{
    Block block = { span, 0, 0, 0 };
    return block;
}

/* The physical list partitions the entire arena. Merging therefore needs no
 * additional storage and also recovers the intervening header bytes. */
static void coalesce(void)
{
    size_t offset = 0;
    while (offset < arena_bytes) {
        Block block = load_block(offset);
        if (block.requested == 0) {
            while (block.span < arena_bytes - offset) {
                Block next = load_block(offset + block.span);
                if (next.requested != 0)
                    break;
                block.span += next.span;
            }
            store_block(offset, block);
        }
        offset += block.span;
    }
}

/* Keep a short unusable tail in the allocation rather than emitting a header
 * that would not fit. Any such tail is recovered when this block is freed. */
static void finish_block(size_t offset, Block block, size_t needed)
{
    size_t remainder = block.span - needed;
    if (remainder > sizeof(Block)) {
        block.span = needed;
        store_block(offset + needed, free_block(remainder));
    }
    store_block(offset, block);
}

static int find_block(void *ptr, size_t *offset_out, Block *block_out)
{
    size_t offset = 0;
    if (ptr == NULL)
        return 0;
    while (offset < arena_bytes) {
        Block block = load_block(offset);
        if (block.requested != 0 &&
            arena + offset + block.user_offset == (unsigned char *)ptr) {
            *offset_out = offset;
            *block_out = block;
            return 1;
        }
        offset += block.span;
    }
    return 0;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    arena = NULL;
    arena_bytes = 0;
    if (pool == NULL || pool_bytes <= sizeof(Block))
        return;
    /* Reject a numerically wrapping address range before doing arithmetic. */
    if (pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;
    arena = (unsigned char *)pool;
    arena_bytes = pool_bytes;
    store_block(0, free_block(pool_bytes));
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t offset = 0;
    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0)
        return NULL;

    while (offset < arena_bytes) {
        Block block = load_block(offset);
        if (block.requested == 0) {
            uintptr_t address = (uintptr_t)(arena + offset + sizeof(Block));
            size_t residue = (size_t)(address & (alignment - 1));
            size_t padding = residue == 0 ? 0 : alignment - residue;
            size_t available = block.span - sizeof(Block);
            if (padding <= available && size <= available - padding) {
                /* A large alignment gap can itself remain a usable free
                 * block. Small gaps belong to the allocated block. */
                if (padding > sizeof(Block)) {
                    store_block(offset, free_block(padding));
                    offset += padding;
                    block.span -= padding;
                    padding = 0;
                }
                block.requested = size;
                block.user_offset = sizeof(Block) + padding;
                block.alignment = alignment;
                finish_block(offset, block, block.user_offset + size);
                return arena + offset + block.user_offset;
            }
        }
        offset += block.span;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

void allocator_free(void *ptr)
{
    size_t offset;
    Block block;
    if (!find_block(ptr, &offset, &block))
        return;
    store_block(offset, free_block(block.span));
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t offset;
    Block block;
    size_t needed;
    size_t combined;
    void *replacement;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!find_block(ptr, &offset, &block))
        return NULL;
    if (new_size > SIZE_MAX - block.user_offset)
        return NULL;
    needed = block.user_offset + new_size;

    /* Examine neighboring blocks without modifying any metadata. Failure
     * leaves both the original allocation and its contents intact. */
    combined = block.span;
    while (combined < needed && combined < arena_bytes - offset) {
        Block next = load_block(offset + combined);
        if (next.requested != 0)
            break;
        combined += next.span;
    }
    if (combined >= needed) {
        block.span = combined;
        block.requested = new_size;
        finish_block(offset, block, needed);
        coalesce();
        return ptr;
    }

    replacement = allocator_aligned_alloc(block.alignment, new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr,
           block.requested < new_size ? block.requested : new_size);
    allocator_free(ptr);
    return replacement;
}
