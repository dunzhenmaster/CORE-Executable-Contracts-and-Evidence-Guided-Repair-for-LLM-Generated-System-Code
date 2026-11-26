/*
 * allocator.c — fixed-pool allocator with coalescing free blocks.
 *
 * Layout: the pool is carved into blocks kept in a doubly linked list in
 * address order. Every block starts with a fixed header:
 *
 *     [ block_t header | pad | payload ... (optional unsplit tail slack) ]
 *
 * `pad` is the gap between the end of the header and the start of the
 * payload; it lets allocator_aligned_alloc() honor an arbitrary alignment
 * without moving the header. `total` counts header + pad + payload + any
 * unsplit tail slack, so the next block always starts at
 * (unsigned char *)block + total and every block start stays 8-byte
 * aligned (totals are always multiples of 8).
 *
 * Allocation is first fit over the list; a fitting free block is carved
 * and an oversized tail is split off as a new free block. Freeing marks
 * the block free and merges it with free neighbours on both sides.
 * Realloc shrinks or grows in place (absorbing following free blocks when
 * needed); otherwise it allocates, copies the old payload and frees.
 *
 * All bookkeeping lives inside the pool; no system allocator is used.
 */

#include "allocator.h"

#include <stdint.h>

typedef struct block {
    size_t        total;   /* bytes from block start to the next block */
    size_t        payload; /* requested payload bytes while in use     */
    size_t        pad;     /* gap between header end and payload start */
    size_t        align;   /* alignment this payload was carved for    */
    struct block *prev;    /* previous block, in address order         */
    struct block *next;    /* next block, in address order             */
    int           isfree;  /* nonzero while the block is free          */
} block_t;

#define HDR_SIZE  (sizeof(block_t))
#define MIN_ALIGN ((size_t)8)
#define DEF_ALIGN ((size_t)2 * sizeof(void *)) /* malloc() alignment */
#define MIN_SPLIT (HDR_SIZE + (size_t)16)      /* smallest split tail */

static block_t *g_head; /* first block; blocks are kept in address order */
static size_t   g_size; /* usable pool bytes */

static size_t align_val_up(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static unsigned char *align_ptr_up(unsigned char *p, size_t a)
{
    return (unsigned char *)align_val_up((uintptr_t)p, a);
}

/*
 * Carve `size` payload bytes at `alignment` out of the first free block
 * that fits. Returns the payload pointer, or NULL.
 */
static void *alloc_core(size_t size, size_t alignment)
{
    block_t *b;

    if (!g_head)
        return NULL;
    if (alignment < MIN_ALIGN)
        alignment = MIN_ALIGN;
    if (size > g_size)
        return NULL;
    if (size > SIZE_MAX - HDR_SIZE - 2 * alignment - MIN_ALIGN)
        return NULL;

    for (b = g_head; b; b = b->next) {
        unsigned char *bstart, *bend, *pstart, *pend, *split;
        size_t leftover;

        if (!b->isfree)
            continue;
        bstart = (unsigned char *)b;
        bend   = bstart + b->total;
        pstart = align_ptr_up(bstart + HDR_SIZE, alignment);
        pend   = pstart + size;
        if (pend > bend)
            continue;
        split = align_ptr_up(pend, MIN_ALIGN);
        if (split > bend)
            continue;
        leftover = (size_t)(bend - split);

        b->pad     = (size_t)(pstart - (bstart + HDR_SIZE));
        b->payload = size;
        b->align   = alignment;
        b->isfree  = 0;

        if (leftover >= MIN_SPLIT) {
            block_t *nb = (block_t *)split;
            nb->total   = leftover;
            nb->payload = 0;
            nb->pad     = 0;
            nb->align   = MIN_ALIGN;
            nb->isfree  = 1;
            nb->prev    = b;
            nb->next    = b->next;
            if (nb->next)
                nb->next->prev = nb;
            b->next  = nb;
            b->total = (size_t)(split - bstart);
        }
        return pstart;
    }
    return NULL;
}

/* Find the in-use block whose payload starts exactly at ptr. */
static block_t *find_block(const void *ptr)
{
    const unsigned char *p = (const unsigned char *)ptr;
    block_t *b;

    for (b = g_head; b; b = b->next) {
        unsigned char *ps;

        if (b->isfree)
            continue;
        ps = (unsigned char *)b + HDR_SIZE + b->pad;
        if (p == ps)
            return b;
    }
    return NULL;
}

static void absorb_next(block_t *b)
{
    block_t *n = b->next;

    b->total += n->total;
    b->next = n->next;
    if (b->next)
        b->next->prev = b;
}

static void coalesce(block_t *b)
{
    if (b->next && b->next->isfree)
        absorb_next(b);
    if (b->prev && b->prev->isfree) {
        block_t *p = b->prev;

        p->total += b->total;
        p->next = b->next;
        if (p->next)
            p->next->prev = p;
    }
}

/*
 * While resizing in place, hand back an unused tail when it is large
 * enough to be a usable block; always record the new payload size.
 */
static void split_tail(block_t *b, size_t size)
{
    unsigned char *bstart = (unsigned char *)b;
    unsigned char *ps     = bstart + HDR_SIZE + b->pad;
    unsigned char *bend   = bstart + b->total;
    unsigned char *split  = align_ptr_up(ps + size, MIN_ALIGN);
    size_t leftover = 0;

    if (split <= bend)
        leftover = (size_t)(bend - split);

    if (leftover >= MIN_SPLIT) {
        block_t *nb = (block_t *)split;

        nb->total   = leftover;
        nb->payload = 0;
        nb->pad     = 0;
        nb->align   = MIN_ALIGN;
        nb->isfree  = 1;
        nb->prev    = b;
        nb->next    = b->next;
        if (nb->next)
            nb->next->prev = nb;
        b->next  = nb;
        b->total = (size_t)(split - bstart);
    }
    b->payload = size;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t s, e;
    block_t  *b;

    g_head = NULL;
    g_size = 0;
    if (!pool)
        return;

    s = ((uintptr_t)pool + MIN_ALIGN - 1) & ~((uintptr_t)MIN_ALIGN - 1);
    e = ((uintptr_t)pool + pool_bytes) & ~((uintptr_t)MIN_ALIGN - 1);
    if (e < s || e - s < HDR_SIZE)
        return;

    b = (block_t *)s;
    b->total   = (size_t)(e - s);
    b->payload = 0;
    b->pad     = 0;
    b->align   = MIN_ALIGN;
    b->prev    = NULL;
    b->next    = NULL;
    b->isfree  = 1;

    g_head = b;
    g_size = (size_t)(e - s);
}

void *allocator_malloc(size_t size)
{
    return alloc_core(size, DEF_ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    return alloc_core(size, alignment);
}

void allocator_free(void *ptr)
{
    block_t *b = find_block(ptr);

    if (!b)
        return;
    b->isfree  = 1;
    b->payload = 0;
    coalesce(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block_t *b;
    size_t   cap, need, n, i;
    void    *np;
    unsigned char *src, *dst;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > g_size)
        return NULL;

    b = find_block(ptr);
    if (!b)
        return NULL;

    /* Shrink, or the existing slack is already big enough. */
    cap = b->total - HDR_SIZE - b->pad;
    if (new_size <= cap) {
        split_tail(b, new_size);
        return ptr;
    }

    /* Grow in place by absorbing following free blocks. */
    need = HDR_SIZE + b->pad + new_size;
    while (b->next && b->next->isfree && b->total < need)
        absorb_next(b);
    cap = b->total - HDR_SIZE - b->pad;
    if (new_size <= cap) {
        split_tail(b, new_size);
        return ptr;
    }

    /* Otherwise move: allocate, copy, free. */
    np = alloc_core(new_size, b->align);
    if (!np)
        return NULL;
    src = (unsigned char *)ptr;
    dst = (unsigned char *)np;
    n = b->payload < new_size ? b->payload : new_size;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
    allocator_free(ptr);
    return np;
}
