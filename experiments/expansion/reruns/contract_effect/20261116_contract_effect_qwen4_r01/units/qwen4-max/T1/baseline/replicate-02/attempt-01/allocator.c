#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct Block {
    size_t size; /* total block bytes, including this header */
    size_t free;
} Block;

#define HDR_SIZE sizeof(Block)
#define MIN_PAYLOAD 16
#define MIN_BLOCK (HDR_SIZE + MIN_PAYLOAD)
#define GRAN 16

static unsigned char *pool_base;
static size_t pool_bytes_total;

static size_t align_up(size_t x, size_t a) {
    return (x + (a - 1)) & ~(a - 1);
}

static Block *block_at(size_t off) {
    return (Block *)(pool_base + off);
}

static size_t round_payload(size_t size) {
    if (size < MIN_PAYLOAD) size = MIN_PAYLOAD;
    return align_up(size, GRAN);
}

void allocator_init(void *pool, size_t pool_bytes) {
    pool_base = NULL;
    pool_bytes_total = 0;
    if (!pool) return;

    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned = (start + (GRAN - 1)) & ~(uintptr_t)(GRAN - 1);
    size_t skip = (size_t)(aligned - start);
    if (pool_bytes <= skip) return;
    size_t usable = (pool_bytes - skip) & ~(size_t)(GRAN - 1);
    if (usable < MIN_BLOCK) return;

    pool_base = (unsigned char *)aligned;
    pool_bytes_total = usable;

    Block *b = block_at(0);
    b->size = usable;
    b->free = 1;
}

static void split_block(size_t off, size_t need) {
    Block *b = block_at(off);
    size_t rest = b->size - need;
    if (rest >= MIN_BLOCK) {
        b->size = need;
        Block *r = block_at(off + need);
        r->size = rest;
        r->free = 1;
    }
}

static void coalesce_free(void) {
    size_t off = 0;
    while (off < pool_bytes_total) {
        Block *b = block_at(off);
        if (b->free) {
            size_t next = off + b->size;
            while (next < pool_bytes_total) {
                Block *n = block_at(next);
                if (!n->free) break;
                b->size += n->size;
                next += n->size;
            }
        }
        off += b->size;
    }
}

void *allocator_malloc(size_t size) {
    if (!pool_base) return NULL;
    if (size > SIZE_MAX - HDR_SIZE - GRAN) return NULL;
    size_t need = HDR_SIZE + round_payload(size);
    if (need > pool_bytes_total) return NULL;

    size_t off = 0;
    while (off < pool_bytes_total) {
        Block *b = block_at(off);
        if (b->free && b->size >= need) {
            split_block(off, need);
            b->free = 0;
            return pool_base + off + HDR_SIZE;
        }
        off += b->size;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!pool_base) return NULL;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) return NULL;
    if (alignment < GRAN) alignment = GRAN;
    if (size > SIZE_MAX - HDR_SIZE - GRAN) return NULL;
    if (alignment > pool_bytes_total) return NULL;
    size_t need = HDR_SIZE + round_payload(size);

    size_t off = 0;
    size_t prev_off = (size_t)-1;
    while (off < pool_bytes_total) {
        Block *b = block_at(off);
        if (b->free) {
            uintptr_t base_addr = (uintptr_t)(pool_base + off);
            uintptr_t payload = (base_addr + HDR_SIZE + MIN_BLOCK + (alignment - 1))
                                & ~(uintptr_t)(alignment - 1);
            size_t front = (size_t)(payload - HDR_SIZE - base_addr);
            if (front <= b->size && need <= b->size - front) {
                /* carve the front padding off as a free block */
                size_t rest = b->size - front;
                b->size = front;
                Block *nb = block_at(off + front);
                nb->size = rest;
                nb->free = 0;
                split_block(off + front, need);
                if (prev_off != (size_t)-1) {
                    Block *p = block_at(prev_off);
                    if (p->free) {
                        p->size += b->size;
                    }
                }
                return pool_base + off + front + HDR_SIZE;
            }
        }
        prev_off = off;
        off += b->size;
    }
    return NULL;
}

/* Returns offset of the in-use block whose payload is ptr, or (size_t)-1. */
static size_t find_block(const void *ptr) {
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)pool_base;
    if (p < base + HDR_SIZE || p >= base + pool_bytes_total) return (size_t)-1;
    size_t target = (size_t)(p - base) - HDR_SIZE;
    size_t off = 0;
    while (off < pool_bytes_total) {
        Block *b = block_at(off);
        if (off == target) return b->free ? (size_t)-1 : off;
        if (off > target) return (size_t)-1;
        off += b->size;
    }
    return (size_t)-1;
}

void allocator_free(void *ptr) {
    if (!ptr || !pool_base) return;
    size_t off = find_block(ptr);
    if (off == (size_t)-1) return;
    block_at(off)->free = 1;
    coalesce_free();
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!pool_base) return NULL;
    size_t off = find_block(ptr);
    if (off == (size_t)-1) return NULL;
    if (new_size > SIZE_MAX - HDR_SIZE - GRAN) return NULL;

    Block *b = block_at(off);
    size_t capacity = b->size - HDR_SIZE;
    if (new_size <= capacity) return ptr;

    size_t need = HDR_SIZE + round_payload(new_size);
    size_t next = off + b->size;
    if (next < pool_bytes_total) {
        Block *n = block_at(next);
        if (n->free && b->size <= need && n->size >= need - b->size) {
            b->size += n->size;
            split_block(off, need);
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, capacity < new_size ? capacity : new_size);
    allocator_free(ptr);
    return np;
}