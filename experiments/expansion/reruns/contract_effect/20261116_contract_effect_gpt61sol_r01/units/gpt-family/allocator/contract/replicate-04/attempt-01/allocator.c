#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers are copied rather than dereferenced: the pool and split points
 * need not have alignment suitable for a C structure.  Each span includes
 * its header, any alignment padding, and its payload. */
typedef struct {
    size_t span;
    size_t size;          /* Zero denotes a free span. */
    size_t data_offset;   /* Payload offset relative to this header. */
} block_header;

static unsigned char *pool_base;
static size_t pool_length;

static block_header read_header(size_t offset)
{
    block_header header;
    memcpy(&header, pool_base + offset, sizeof(header));
    return header;
}

static void write_header(size_t offset, block_header header)
{
    memcpy(pool_base + offset, &header, sizeof(header));
}

/* Physical ordering makes adjacent free spans straightforward to merge. */
static void coalesce(void)
{
    size_t offset = 0;

    while (offset < pool_length) {
        block_header header = read_header(offset);
        if (header.size == 0) {
            while (header.span < pool_length - offset) {
                block_header next = read_header(offset + header.span);
                if (next.size != 0)
                    break;
                header.span += next.span;
            }
            write_header(offset, header);
        }
        offset += header.span;
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    block_header initial;

    pool_base = NULL;
    pool_length = 0;
    if (pool == NULL || pool_bytes <= sizeof(block_header))
        return;
    /* Keep all address calculations representable, including the end. */
    if (pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;

    pool_base = (unsigned char *)pool;
    pool_length = pool_bytes;
    initial.span = pool_bytes;
    initial.size = 0;
    initial.data_offset = 0;
    write_header(0, initial);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t offset = 0;

    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0 || alignment > UINTPTR_MAX)
        return NULL;

    while (offset < pool_length) {
        block_header header = read_header(offset);
        if (header.size == 0) {
            uintptr_t start = (uintptr_t)(pool_base + offset + sizeof(header));
            size_t remainder = (size_t)(start % alignment);
            size_t padding = remainder == 0 ? 0 : alignment - remainder;
            size_t available = header.span - sizeof(header);

            /* Subtraction-based checks also reject overflowing requests. */
            if (padding <= available && size <= available - padding) {
                size_t used = sizeof(header) + padding + size;
                size_t remaining = header.span - used;
                if (remaining > sizeof(block_header)) {
                    block_header tail;
                    tail.span = remaining;
                    tail.size = 0;
                    tail.data_offset = 0;
                    write_header(offset + used, tail);
                    header.span = used;
                }
                header.size = size;
                header.data_offset = sizeof(header) + padding;
                write_header(offset, header);
                return pool_base + offset + header.data_offset;
            }
        }
        offset += header.span;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

static int find_live_block(void *ptr, size_t *found_offset,
                           block_header *found_header)
{
    size_t offset = 0;

    while (offset < pool_length) {
        block_header header = read_header(offset);
        if (header.size != 0 &&
            ptr == (void *)(pool_base + offset + header.data_offset)) {
            *found_offset = offset;
            *found_header = header;
            return 1;
        }
        offset += header.span;
    }
    return 0;
}

void allocator_free(void *ptr)
{
    size_t offset;
    block_header header;

    if (ptr == NULL || !find_live_block(ptr, &offset, &header))
        return;
    header.size = 0;
    header.data_offset = 0;
    write_header(offset, header);
    coalesce();
}

/* Keep the requested prefix of a span, releasing a usable trailing span. */
static void resize_span(size_t offset, block_header header, size_t new_size)
{
    size_t used = header.data_offset + new_size;
    size_t remaining = header.span - used;

    if (remaining > sizeof(block_header)) {
        block_header tail;
        tail.span = remaining;
        tail.size = 0;
        tail.data_offset = 0;
        write_header(offset + used, tail);
        header.span = used;
    }
    header.size = new_size;
    write_header(offset, header);
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t offset;
    block_header header;
    void *replacement;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!find_live_block(ptr, &offset, &header))
        return NULL;

    if (new_size <= header.span - header.data_offset) {
        resize_span(offset, header, new_size);
        return ptr;
    }

    /* Grow without moving when the next physical span is free.  No state
     * changes occur until the entire new request is known to fit. */
    if (header.span < pool_length - offset) {
        block_header next = read_header(offset + header.span);
        if (next.size == 0) {
            size_t combined = header.span + next.span;
            if (new_size <= combined - header.data_offset) {
                header.span = combined;
                resize_span(offset, header, new_size);
                return ptr;
            }
        }
    }

    replacement = allocator_malloc(new_size);
    if (replacement == NULL)
        return NULL;
    memcpy(replacement, ptr, header.size < new_size ? header.size : new_size);
    allocator_free(ptr);
    return replacement;
}
