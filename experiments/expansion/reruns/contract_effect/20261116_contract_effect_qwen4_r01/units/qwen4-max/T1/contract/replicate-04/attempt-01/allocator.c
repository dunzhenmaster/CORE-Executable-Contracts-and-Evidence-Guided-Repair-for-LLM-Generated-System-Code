#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define MAX_BLOCKS 8192

typedef struct {
    size_t offset;
    size_t size;
    size_t alignment;
} block_t;

static block_t blocks[MAX_BLOCKS];
static size_t block_count;
static unsigned char *pool_base;
static size_t pool_size;

void allocator_init(void *pool, size_t pool_bytes) {
    block_count = 0;
    pool_base = (unsigned char *)pool;
    pool_size = pool ? pool_bytes : 0;
}

static int find_block(const void *ptr) {
    if (!ptr || !pool_base) return -1;
    uintptr_t addr = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)pool_base;
    if (addr < base || addr - base >= pool_size) return -1;
    size_t off = (size_t)(addr - base);
    for (size_t i = 0; i < block_count; i++) {
        if (blocks[i].offset == off) return (int)i;
    }
    return -1;
}

static void remove_block(size_t idx) {
    memmove(&blocks[idx], &blocks[idx + 1],
            (block_count - idx - 1) * sizeof(block_t));
    block_count--;
}

static int insert_block(size_t offset, size_t size, size_t alignment) {
    if (block_count >= MAX_BLOCKS) return 0;
    size_t pos = 0;
    while (pos < block_count && blocks[pos].offset < offset) pos++;
    memmove(&blocks[pos + 1], &blocks[pos],
            (block_count - pos) * sizeof(block_t));
    blocks[pos].offset = offset;
    blocks[pos].size = size;
    blocks[pos].alignment = alignment;
    block_count++;
    return 1;
}

/* First-fit over the gaps between live blocks; gaps are implicitly coalesced. */
static void *alloc_internal(size_t alignment, size_t size) {
    if (!pool_base || size == 0 || size > pool_size) return NULL;
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL;

    uintptr_t base = (uintptr_t)pool_base;
    size_t gap_start = 0;
    for (size_t i = 0; i <= block_count; i++) {
        size_t gap_end = (i < block_count) ? blocks[i].offset : pool_size;
        size_t gap_len = gap_end - gap_start;
        uintptr_t addr = base + gap_start;
        uintptr_t aligned = (addr + alignment - 1) & ~(uintptr_t)(alignment - 1);
        size_t padding = (size_t)(aligned - addr);
        if (gap_len >= padding && gap_len - padding >= size) {
            size_t offset = gap_start + padding;
            if (!insert_block(offset, size, alignment)) return NULL;
            return pool_base + offset;
        }
        if (i < block_count)
            gap_start = blocks[i].offset + blocks[i].size;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_internal(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment % sizeof(void *) != 0) return NULL;
    return alloc_internal(alignment, size);
}

void allocator_free(void *ptr) {
    int idx = find_block(ptr);
    if (idx >= 0) remove_block((size_t)idx);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    int idx = find_block(ptr);
    if (idx < 0) return NULL;
    size_t i = (size_t)idx;
    size_t old_size = blocks[i].size;
    size_t limit = (i + 1 < block_count) ? blocks[i + 1].offset : pool_size;

    if (new_size <= limit - blocks[i].offset) {
        blocks[i].size = new_size;
        return ptr;
    }

    void *fresh = alloc_internal(blocks[i].alignment, new_size);
    if (!fresh) return NULL;
    memcpy(fresh, ptr, old_size < new_size ? old_size : new_size);
    remove_block(i);
    return fresh;
}