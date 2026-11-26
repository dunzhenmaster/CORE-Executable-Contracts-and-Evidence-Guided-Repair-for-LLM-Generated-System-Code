#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Headers and block sizes have a 16-byte stride.  The last word of the
 * header, or a word in alignment padding, records the owning block. */
typedef struct Block {
    size_t size;
    size_t user_size;
    struct Block *next;
    struct Block *prev;
    int in_use;
    unsigned char pad[12];
} Block;

#define HDR_SIZE sizeof(Block)
#define MIN_SPLIT (HDR_SIZE + 16u)

_Static_assert(sizeof(Block) % 16 == 0, "header must keep a 16-byte stride");

static unsigned char *g_pool;
static size_t g_pool_size;
static Block *g_free;
static int g_ready;

static Block *read_back(const unsigned char *u)
{
    Block *b;
    memcpy(&b, u - sizeof b, sizeof b);
    return b;
}

static void write_back(unsigned char *u, Block *b)
{
    memcpy(u - sizeof b, &b, sizeof b);
}

/* Call only after checking that adding 15 cannot overflow. */
static size_t round16(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = NULL;
    g_pool_size = 0;
    g_free = NULL;
    g_ready = 0;

    uintptr_t raw = (uintptr_t)pool;
    if (!pool || raw > UINTPTR_MAX - 15u || pool_bytes > UINTPTR_MAX - raw)
        return;
    uintptr_t base = (raw + 15u) & ~(uintptr_t)15u;
    size_t delta = (size_t)(base - raw);
    if (pool_bytes < delta)
        return;
    size_t avail = (pool_bytes - delta) & ~(size_t)15u;
    if (avail < MIN_SPLIT)
        return;

    g_pool = (unsigned char *)base;
    g_pool_size = avail;
    Block *b = (Block *)g_pool;
    b->size = avail;
    b->user_size = 0;
    b->next = NULL;
    b->prev = NULL;
    b->in_use = 0;
    g_free = b;
    g_ready = 1;
}

static void free_insert(Block *b)
{
    Block *p = NULL;
    Block *q = g_free;
    while (q && (uintptr_t)q < (uintptr_t)b) {
        p = q;
        q = q->next;
    }

    b->in_use = 0;
    b->user_size = 0;
    b->prev = p;
    b->next = q;
    if (p)
        p->next = b;
    else
        g_free = b;
    if (q)
        q->prev = b;

    if (p && (unsigned char *)p + p->size == (unsigned char *)b) {
        p->size += b->size;
        p->next = q;
        if (q)
            q->prev = p;
        b = p;
    }
    if (q && (unsigned char *)b + b->size == (unsigned char *)q) {
        b->size += q->size;
        b->next = q->next;
        if (q->next)
            q->next->prev = b;
    }
}

static void free_unlink(Block *b)
{
    if (b->prev)
        b->prev->next = b->next;
    else
        g_free = b->next;
    if (b->next)
        b->next->prev = b->prev;
}

static void split_tail(Block *b, size_t keep)
{
    size_t rem = b->size - keep;
    if (rem >= MIN_SPLIT) {
        Block *nb = (Block *)((unsigned char *)b + keep);
        nb->size = rem;
        b->size = keep;
        free_insert(nb);
    }
}

/* Fit the actual aligned user range, rather than reserving a worst-case
 * padding amount.  Every addition is bounded before rounding or writing. */
static void *alloc_block(size_t user_size, size_t alignment)
{
    if (!g_ready || user_size == 0 || user_size > SIZE_MAX - HDR_SIZE - 15u)
        return NULL;

    for (Block *b = g_free; b; b = b->next) {
        unsigned char *start = (unsigned char *)b + HDR_SIZE;
        size_t padding = (size_t)((-(uintptr_t)start) & (alignment - 1u));
        size_t capacity = b->size - HDR_SIZE;
        if (padding > capacity || user_size > capacity - padding)
            continue;
        size_t total = HDR_SIZE + padding + user_size;
        if (total > SIZE_MAX - 15u)
            continue;
        size_t need = round16(total);
        if (need > b->size)
            continue;

        free_unlink(b);
        split_tail(b, need);
        b->in_use = 1;
        b->user_size = user_size;
        b->next = NULL;
        b->prev = NULL;
        unsigned char *u = start + padding;
        write_back(u, b);
        return u;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return alloc_block(size, 16u);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0 ||
        alignment % sizeof(void *) != 0)
        return NULL;
    return alloc_block(size, alignment);
}

/* Bounds-check the saved header before dereferencing it. */
static Block *find_block(void *ptr)
{
    if (!g_ready || !ptr)
        return NULL;
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t addr = (uintptr_t)ptr;
    if (addr < base || addr - base < HDR_SIZE || addr - base >= g_pool_size)
        return NULL;
    Block *b = read_back((unsigned char *)ptr);
    uintptr_t header = (uintptr_t)b;
    if (header < base || header - base > g_pool_size - HDR_SIZE ||
        (header - base) % 16u != 0)
        return NULL;
    if (b->size < HDR_SIZE || b->size % 16u != 0 ||
        b->size > g_pool_size - (header - base) || !b->in_use)
        return NULL;
    if (addr < header || addr - header < HDR_SIZE || addr - header >= b->size ||
        b->user_size > b->size - (addr - header))
        return NULL;
    return b;
}

void allocator_free(void *ptr)
{
    Block *b = find_block(ptr);
    if (b)
        free_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    Block *b = find_block(ptr);
    if (!b)
        return NULL;

    /* An aligned allocation may start well after the header.  Its padding
     * remains part of the block, including when shrinking or growing. */
    unsigned char *u = (unsigned char *)ptr;
    size_t offset = (size_t)(u - (unsigned char *)b);
    if (offset > SIZE_MAX - 15u || new_size > SIZE_MAX - offset - 15u)
        return NULL;
    size_t need = round16(offset + new_size);
    size_t old_user = b->user_size;
    if (need <= b->size) {
        split_tail(b, need);
        b->user_size = new_size;
        return ptr;
    }

    unsigned char *next_addr = (unsigned char *)b + b->size;
    if (next_addr < g_pool + g_pool_size) {
        Block *next = (Block *)next_addr;
        /* Do not remove an insufficient neighbor: a failed realloc must
         * leave both the original allocation and the free list unchanged. */
        if (!next->in_use && next->size >= need - b->size) {
            free_unlink(next);
            b->size += next->size;
            split_tail(b, need);
            b->user_size = new_size;
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    memcpy(np, ptr, old_user < new_size ? old_user : new_size);
    allocator_free(ptr);
    return np;
}
