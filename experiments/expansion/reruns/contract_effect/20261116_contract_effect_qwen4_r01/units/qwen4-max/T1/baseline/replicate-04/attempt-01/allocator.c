#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN 16u

typedef struct block {
    size_t size; /* total block bytes, including this header */
    size_t used;
} block_t;

#define HDR sizeof(block_t)
#define MIN_BLOCK (HDR + ALIGN)

static unsigned char *pool_start;
static unsigned char *pool_end;

static size_t round_up(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

static void split_block(block_t *b, size_t need) {
    if (b->size - need >= MIN_BLOCK) {
        block_t *rest = (block_t *)((unsigned char *)b + need);
        rest->size = b->size - need;
        rest->used = 0;
        b->size = need;
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    pool_start = pool_end = NULL;
    if (!pool) return;
    uintptr_t raw = (uintptr_t)pool;
    uintptr_t aligned = (raw + (ALIGN - 1)) & ~(uintptr_t)(ALIGN - 1);
    size_t adj = (size_t)(aligned - raw);
    if (pool_bytes < adj + MIN_BLOCK) return;
    size_t total = (pool_bytes - adj) & ~(size_t)(ALIGN - 1);
    if (total < MIN_BLOCK) return;
    pool_start = (unsigned char *)aligned;
    pool_end = pool_start + total;
    block_t *b = (block_t *)pool_start;
    b->size = total;
    b->used = 0;
}

void *allocator_malloc(size_t size) {
    if (!pool_start || size == 0 || size > SIZE_MAX - HDR - (ALIGN - 1))
        return NULL;
    size_t need = round_up(size, ALIGN) + HDR;
    for (unsigned char *p = pool_start; p < pool_end;) {
        block_t *b = (block_t *)p;
        if (!b->used && b->size >= need) {
            split_block(b, need);
            b->used = 1;
            return p + HDR;
        }
        p += b->size;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!pool_start || size == 0) return NULL;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) return NULL;
    if (alignment < ALIGN) alignment = ALIGN;
    if (size > SIZE_MAX - HDR - (ALIGN - 1)) return NULL;
    size_t need = round_up(size, ALIGN) + HDR;

    for (unsigned char *p = pool_start; p < pool_end;) {
        block_t *b = (block_t *)p;
        if (b->used) {
            p += b->size;
            continue;
        }
        uintptr_t base = (uintptr_t)p + HDR;
        uintptr_t aligned = (base + alignment - 1) & ~(uintptr_t)(alignment - 1);
        if (aligned < base) { /* address space wraparound */
            p += b->size;
            continue;
        }
        size_t lead = (size_t)(aligned - HDR - (uintptr_t)p);
        if (lead != 0 && lead < MIN_BLOCK) {
            p += b->size;
            continue;
        }
        if (b->size - lead < need) {
            p += b->size;
            continue;
        }
        if (lead != 0) {
            block_t *nb = (block_t *)(p + lead);
            nb->size = b->size - lead;
            nb->used = 0;
            b->size = lead; /* leading remainder stays free */
            b = nb;
        }
        split_block(b, need);
        b->used = 1;
        return (void *)aligned;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (!ptr || !pool_start) return;
    block_t *b = (block_t *)((unsigned char *)ptr - HDR);
    b->used = 0;

    block_t *prev = NULL;
    for (unsigned char *p = pool_start; p < pool_end;) {
        block_t *cur = (block_t *)p;
        if (cur == b) break;
        prev = cur;
        p += cur->size;
    }

    unsigned char *next_addr = (unsigned char *)b + b->size;
    if (next_addr < pool_end) {
        block_t *next = (block_t *)next_addr;
        if (!next->used) b->size += next->size;
    }
    if (prev && !prev->used) prev->size += b->size;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    block_t *b = (block_t *)((unsigned char *)ptr - HDR);
    size_t cap = b->size - HDR;
    if (new_size <= cap) return ptr;

    if (new_size > SIZE_MAX - HDR - (ALIGN - 1)) return NULL;
    size_t need = round_up(new_size, ALIGN) + HDR;

    unsigned char *next_addr = (unsigned char *)b + b->size;
    if (next_addr < pool_end) {
        block_t *next = (block_t *)next_addr;
        if (!next->used && b->size + next->size >= need) {
            b->size += next->size;
            split_block(b, need);
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, cap < new_size ? cap : new_size);
    allocator_free(ptr);
    return np;
}