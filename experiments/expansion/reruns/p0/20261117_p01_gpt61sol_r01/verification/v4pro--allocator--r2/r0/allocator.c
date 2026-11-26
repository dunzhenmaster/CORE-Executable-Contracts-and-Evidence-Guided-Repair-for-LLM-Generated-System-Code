/*
 * A pool allocator with in-pool headers, boundary tags and a free list.
 * Block starts and returned payloads are at least 16-byte aligned.
 */
#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct Block {
    size_t        usable;
    size_t        total;
    int           in_use;
    size_t        pad;
    struct Block *next;
    struct Block *prev;
} Block;

#define HDR       sizeof(Block)
#define FTR       sizeof(size_t)
#define ALIGNMENT 16u
#define SPLIT_MIN 80u

_Static_assert(sizeof(Block) % ALIGNMENT == 0,
               "Block header must be a multiple of ALIGNMENT");
_Static_assert(SPLIT_MIN >= sizeof(Block) + sizeof(size_t) + ALIGNMENT,
               "A split must leave room for a usable free block");

static unsigned char *g_pool;
static unsigned char *g_pool_end;
static Block         *g_free;

/* Zero denotes an empty or unrepresentable request. */
static size_t block_total(size_t payload)
{
    size_t overhead = HDR + FTR + ALIGNMENT - 1u;
    if (payload == 0 || payload > SIZE_MAX - overhead)
        return 0;
    if (payload < ALIGNMENT)
        payload = ALIGNMENT;
    return (payload + overhead) & ~(size_t)(ALIGNMENT - 1u);
}

static size_t *footer_of(Block *b)
{
    return (size_t *)((unsigned char *)b + b->total) - 1;
}

static void set_footer(Block *b)
{
    b->usable = b->total - HDR - FTR;
    *footer_of(b) = b->total;
}

static void list_insert(Block *b)
{
    b->next = g_free;
    b->prev = NULL;
    if (g_free)
        g_free->prev = b;
    g_free = b;
}

static void list_remove(Block *b)
{
    if (b->prev)
        b->prev->next = b->next;
    else
        g_free = b->next;
    if (b->next)
        b->next->prev = b->prev;
}

/* b itself is not on the free list; absorb every following free block. */
static void merge_next(Block *b)
{
    unsigned char *end = (unsigned char *)b + b->total;
    while (end < g_pool_end) {
        Block *n = (Block *)end;
        if (n->in_use)
            break;
        list_remove(n);
        b->total += n->total;
        end = (unsigned char *)b + b->total;
    }
    set_footer(b);
}

/* need is a checked total block size; b is not on the free list. */
static void shrink_to(Block *b, size_t need)
{
    if (b->total - need >= SPLIT_MIN) {
        Block *rest = (Block *)((unsigned char *)b + need);
        rest->total = b->total - need;
        rest->in_use = 0;
        b->total = need;
        set_footer(b);
        merge_next(rest);
        list_insert(rest);
    } else {
        set_footer(b);
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t address = (uintptr_t)pool;
    size_t skip = (size_t)((-(uintptr_t)address) & (ALIGNMENT - 1u));
    size_t region;

    g_pool = g_pool_end = NULL;
    g_free = NULL;
    if (!pool || pool_bytes > UINTPTR_MAX - address || skip > pool_bytes)
        return;
    region = (pool_bytes - skip) & ~(size_t)(ALIGNMENT - 1u);
    if (region < block_total(ALIGNMENT))
        return;

    g_pool = (unsigned char *)pool + skip;
    g_pool_end = g_pool + region;
    Block *b = (Block *)g_pool;
    b->total = region;
    b->in_use = 0;
    set_footer(b);
    list_insert(b);
}

void *allocator_malloc(size_t size)
{
    size_t need = block_total(size);
    if (!need)
        return NULL;
    for (Block *b = g_free; b; b = b->next) {
        if (b->total < need)
            continue;
        list_remove(b);
        b->in_use = 1;
        shrink_to(b, need);
        return (unsigned char *)b + HDR;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t need = block_total(size);
    if (!need || !alignment || (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (alignment < ALIGNMENT)
        alignment = ALIGNMENT;

    for (Block *b = g_free; b; b = b->next) {
        uintptr_t payload = (uintptr_t)((unsigned char *)b + HDR);
        size_t front = (size_t)((-(uintptr_t)payload) & (alignment - 1u));
        size_t total = b->total;

        /* Skip to a later aligned position if the first gap cannot hold
         * a free block. All arithmetic remains in sizes until it fits. */
        if (front && front < SPLIT_MIN) {
            size_t gap = SPLIT_MIN - front;
            size_t steps = gap / alignment + (gap % alignment != 0);
            if (steps > (SIZE_MAX - front) / alignment)
                continue;
            front += steps * alignment;
        }
        if (front > total || need > total - front)
            continue;

        list_remove(b);
        if (front) {
            b->total = front;
            b->in_use = 0;
            set_footer(b);
            list_insert(b);
        }
        Block *nb = (Block *)((unsigned char *)b + front);
        nb->total = total - front;
        nb->in_use = 1;
        shrink_to(nb, need);
        return (unsigned char *)nb + HDR;
    }
    return NULL;
}

/* Reject clearly invalid pointers before accessing header fields. */
static Block *allocated_block(void *ptr)
{
    uintptr_t address = (uintptr_t)ptr;
    if (!ptr || !g_pool || address % ALIGNMENT != 0 ||
        address < (uintptr_t)g_pool + HDR ||
        address >= (uintptr_t)g_pool_end)
        return NULL;
    Block *b = (Block *)(address - HDR);
    size_t remaining = (size_t)(g_pool_end - (unsigned char *)b);
    if (remaining < block_total(ALIGNMENT) || b->in_use != 1 ||
        b->total < block_total(ALIGNMENT) || b->total > remaining ||
        b->total % ALIGNMENT != 0)
        return NULL;
    return b;
}

void allocator_free(void *ptr)
{
    Block *b = allocated_block(ptr);
    if (!b)
        return;
    b->in_use = 0;
    merge_next(b);

    if ((unsigned char *)b > g_pool) {
        size_t prev_total = *(size_t *)((unsigned char *)b - FTR);
        Block *p = (Block *)((unsigned char *)b - prev_total);
        if (!p->in_use) {
            /* The previous free block remains in its existing list slot. */
            p->total += b->total;
            set_footer(p);
            return;
        }
    }
    list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    Block *b = allocated_block(ptr);
    size_t need = block_total(new_size);
    if (!b || !need)
        return NULL;
    if (b->total >= need) {
        shrink_to(b, need);
        return ptr;
    }

    /* Commit an in-place expansion only after proving it can succeed. */
    unsigned char *end = (unsigned char *)b + b->total;
    if (end < g_pool_end) {
        Block *n = (Block *)end;
        if (!n->in_use && n->total >= need - b->total) {
            merge_next(b);
            shrink_to(b, need);
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    size_t copy = b->usable < new_size ? b->usable : new_size;
    memmove(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
