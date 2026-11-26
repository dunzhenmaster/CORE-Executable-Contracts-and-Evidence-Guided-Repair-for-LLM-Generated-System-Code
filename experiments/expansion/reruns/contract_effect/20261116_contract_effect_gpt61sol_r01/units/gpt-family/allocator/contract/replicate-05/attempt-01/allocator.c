#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers are copied rather than dereferenced: neither the pool nor a
 * block boundary needs to have the alignment of a C structure. */
typedef struct block_header {
    size_t span;       /* Entire extent, including this header. */
    size_t size;       /* Requested usable bytes; zero denotes a free block. */
    size_t offset;     /* User pointer's offset from this header. */
} block_header;

static unsigned char *pool_base;
static size_t pool_size;

static block_header read_header(size_t position)
{
    block_header h;
    memcpy(&h, pool_base + position, sizeof h);
    return h;
}

static void write_header(size_t position, block_header h)
{
    memcpy(pool_base + position, &h, sizeof h);
}

/* All extents partition the pool, so summing adjacent spans cannot overflow. */
static void coalesce(void)
{
    size_t position = 0;
    while (position < pool_size) {
        block_header h = read_header(position);
        if (h.size == 0) {
            while (h.span < pool_size - position) {
                block_header next = read_header(position + h.span);
                if (next.size != 0)
                    break;
                h.span += next.span;
            }
            write_header(position, h);
        }
        position += h.span;
    }
}

static int find_block(void *ptr, size_t *position, block_header *header)
{
    size_t p = 0;
    while (p < pool_size) {
        block_header h = read_header(p);
        if (h.size != 0 && (void *)(pool_base + p + h.offset) == ptr) {
            *position = p;
            *header = h;
            return 1;
        }
        p += h.span;
    }
    return 0;
}

/* Commit an allocation or resize, returning surplus space to the free list.
 * The caller has already established that offset + size fits the extent. */
static void commit_block(size_t position, block_header h, size_t size)
{
    size_t needed = h.offset + size;
    size_t remaining = h.span - needed;
    if (remaining > sizeof(block_header)) {
        block_header tail = { remaining, 0, 0 };
        write_header(position + needed, tail);
        h.span = needed;
    }
    h.size = size;
    write_header(position, h);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    pool_base = NULL;
    pool_size = 0;
    if (pool == NULL || pool_bytes <= sizeof(block_header))
        return;
    if (pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;

    pool_base = (unsigned char *)pool;
    pool_size = pool_bytes;
    {
        block_header initial = { pool_size, 0, 0 };
        write_header(0, initial);
    }
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t position = 0;
    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0)
        return NULL;

    while (position < pool_size) {
        block_header h = read_header(position);
        if (h.size == 0) {
            uintptr_t start = (uintptr_t)(pool_base + position + sizeof h);
            size_t remainder = start % alignment;
            size_t padding = remainder == 0 ? 0 : alignment - remainder;
            /* Subtractions make even SIZE_MAX requests safe to reject. */
            if (padding <= h.span - sizeof h) {
                size_t offset = sizeof h + padding;
                if (size <= h.span - offset) {
                    h.offset = offset;
                    commit_block(position, h, size);
                    return pool_base + position + offset;
                }
            }
        }
        position += h.span;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

void allocator_free(void *ptr)
{
    size_t position;
    block_header h;
    if (ptr == NULL || !find_block(ptr, &position, &h))
        return;
    h.size = 0;
    h.offset = 0;
    write_header(position, h);
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t position;
    block_header h;
    void *replacement;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!find_block(ptr, &position, &h))
        return NULL;

    if (new_size <= h.span - h.offset) {
        commit_block(position, h, new_size);
        coalesce();
        return ptr;
    }

    /* Grow into a free successor before attempting a moving resize. No
     * state is changed unless the whole enlarged request fits. */
    if (h.span < pool_size - position) {
        block_header next = read_header(position + h.span);
        if (next.size == 0 && new_size <= h.span + next.span - h.offset) {
            h.span += next.span;
            commit_block(position, h, new_size);
            coalesce();
            return ptr;
        }
    }

    replacement = allocator_malloc(new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, h.size < new_size ? h.size : new_size);
    allocator_free(ptr);
    return replacement;
}
