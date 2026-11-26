/*
 * allocator.c -- boundary-tag first-fit allocator over a caller-provided pool.
 *
 * Design
 * ------
 * The pool is carved into blocks. Every block begins with a two-word header:
 *
 *     size_t size;      total block size in bytes, low bits carry flags:
 *                         bit 0 : block is allocated
 *                         bit 1 : the physically preceding block is allocated
 *     size_t prev_size; total size of the physically preceding block (0 if none)
 *
 * Block sizes are always multiples of ALIGN_UNIT (16) and every block start is
 * therefore 16-byte aligned. Free blocks keep their payload at the same offset
 * as an allocated block would, so headers sit immediately in front of user
 * pointers and every block is a boundary tag. Free blocks additionally store
 * next/prev list links at the start of their payload.
 *
 * All bookkeeping lives either in the pool itself or in statics owned by this
 * module. No system allocator, threads, atomics, barriers or signals are used.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_UNIT ((size_t)16)

typedef struct Block {
    size_t size;      /* total size incl. header; flags in low two bits */
    size_t prev_size; /* total size of physically preceding block, 0 if none */
} Block;

typedef struct FreeNode {
    struct FreeNode *next;
    struct FreeNode *prev;
} FreeNode;

#define HDR      (((size_t)sizeof(Block) + ALIGN_UNIT - 1) & ~(ALIGN_UNIT - 1))
#define F_ALLOC  ((size_t)1)
#define F_PREV   ((size_t)2)
#define F_MASK   ((size_t)3)

/* Smallest block that can hold a header plus both free-list links. */
#define MIN_BLK  (((HDR + sizeof(FreeNode) + ALIGN_UNIT - 1) / ALIGN_UNIT) * ALIGN_UNIT)

static unsigned char *g_base;   /* first managed byte, ALIGN_UNIT aligned */
static unsigned char *g_limit;  /* one past the last managed byte */
static FreeNode *g_free;        /* head of the free list */
static int g_init;

static size_t blk_size(const Block *b)
{
    return b->size & ~F_MASK;
}

static FreeNode *node_of(Block *b)
{
    return (FreeNode *)(void *)((unsigned char *)b + HDR);
}

static Block *next_of(Block *b)
{
    unsigned char *n = (unsigned char *)b + blk_size(b);
    return (n < g_limit) ? (Block *)(void *)n : NULL;
}

/* Push a free block onto the free list and update its successor's tags. */
static void list_push(Block *b)
{
    FreeNode *n = node_of(b);
    n->prev = NULL;
    n->next = g_free;
    if (g_free)
        g_free->prev = n;
    g_free = n;

    {
        Block *nb = next_of(b);
        if (nb) {
            nb->prev_size = blk_size(b);
            nb->size &= ~F_PREV;
        }
    }
}

static void list_pop(Block *b)
{
    FreeNode *n = node_of(b);
    if (n->prev)
        n->prev->next = n->next;
    else
        g_free = n->next;
    if (n->next)
        n->next->prev = n->prev;
    n->next = NULL;
    n->prev = NULL;
}

/* Turn [b, b+total) into a free block. prev_allocated describes the block
 * physically before b (1 when b is the first block or follows a used block). */
static void make_free(Block *b, size_t total, int prev_allocated)
{
    b->size = total | (prev_allocated ? F_PREV : 0);
    list_push(b);
}

static size_t norm_size(size_t n)
{
    if (n == 0 || n > SIZE_MAX - HDR - (ALIGN_UNIT - 1))
        return 0;
    return (n + ALIGN_UNIT - 1) & ~(ALIGN_UNIT - 1);
}

/*
 * Carve an aligned piece out of free block b (capacity cap). "gap" is the
 * distance from b's payload to the desired aligned payload; the chosen size
 * leaves enough room for the requested payload. When the leftover tail is
 * smaller than MIN_BLK it is absorbed into the allocation.
 */
static void *carve(Block *b, size_t cap, size_t gap, size_t need)
{
    size_t used = gap + need;
    size_t rest;
    size_t core;
    int prev_alloc;
    unsigned char *p;
    Block *t;

    if (cap - used != 0 && cap - used < MIN_BLK)
        used = cap;
    rest = cap - used;
    prev_alloc = (b->size & F_PREV) ? 1 : 0;

    list_pop(b);

    p = (unsigned char *)b + gap;
    t = (Block *)(void *)p;
    core = used - gap;
    t->size = core | F_ALLOC | ((gap == 0 && prev_alloc) ? F_PREV : 0);
    if (gap != 0) {
        t->prev_size = gap;
        make_free(b, gap, prev_alloc);
    }

    if (rest != 0) {
        Block *tail = (Block *)(void *)((unsigned char *)t + core);
        Block *nb;
        tail->prev_size = core;
        tail->size = rest | F_PREV;
        nb = (Block *)(void *)((unsigned char *)tail + rest);
        if ((unsigned char *)nb < g_limit && !(nb->size & F_ALLOC)) {
            list_pop(nb);
            tail->size = (rest + blk_size(nb)) | F_PREV;
        }
        list_push(tail);
    } else {
        Block *nb = (Block *)(void *)((unsigned char *)t + core);
        if ((unsigned char *)nb < g_limit) {
            nb->prev_size = core;
            nb->size |= F_PREV;
        }
    }

    return (void *)((unsigned char *)t + HDR);
}

static void *alloc_impl(size_t size, size_t align)
{
    size_t need;
    FreeNode *node;

    if (!g_init)
        return NULL;
    if (align == 0 || (align & (align - 1)) != 0 ||
        align % sizeof(void *) != 0)
        return NULL;
    if (align < ALIGN_UNIT)
        align = ALIGN_UNIT;

    need = norm_size(size);
    if (need == 0)
        return NULL;
    need += HDR;
    if (need < MIN_BLK)
        need = MIN_BLK;
    if (need > (size_t)(g_limit - g_base))
        return NULL;

    for (node = g_free; node != NULL; node = node->next) {
        Block *b = (Block *)(void *)((unsigned char *)node - HDR);
        size_t cap = blk_size(b);
        uintptr_t payload = (uintptr_t)((unsigned char *)b + HDR);
        size_t gap = (size_t)((-(uintptr_t)payload) & (uintptr_t)(align - 1));

        /* A prefix must be large enough to hold a free block. Advancing by
         * whole alignment units retains the requested payload alignment. */
        while (gap != 0 && gap < MIN_BLK) {
            if (align > SIZE_MAX - gap) {
                gap = SIZE_MAX;
                break;
            }
            gap += align;
        }
        if (cap >= gap && cap - gap >= need)
            return carve(b, cap, gap, need);
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw;
    uintptr_t aligned;
    size_t skip;
    size_t avail;
    Block *b;

    g_init = 0;
    g_base = NULL;
    g_limit = NULL;
    g_free = NULL;

    if (pool == NULL)
        return;

    raw = (uintptr_t)pool;
    if (raw > UINTPTR_MAX - (ALIGN_UNIT - 1) ||
        pool_bytes > UINTPTR_MAX - raw)
        return;
    aligned = (raw + (ALIGN_UNIT - 1)) & ~(uintptr_t)(ALIGN_UNIT - 1);
    skip = (size_t)(aligned - raw);
    if (pool_bytes <= skip)
        return;

    avail = (pool_bytes - skip) & ~(ALIGN_UNIT - 1);
    if (avail < MIN_BLK)
        return;

    g_base = (unsigned char *)aligned;
    g_limit = g_base + avail;

    b = (Block *)(void *)g_base;
    b->prev_size = 0;
    b->size = 0;
    make_free(b, avail, 1);
    g_init = 1;
}

void *allocator_malloc(size_t size)
{
    return alloc_impl(size, ALIGN_UNIT);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    return alloc_impl(size, alignment);
}

void allocator_free(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    Block *b;
    Block *start;
    size_t total;
    int prev_alloc;
    Block *nb;

    if (ptr == NULL || !g_init)
        return;
    if (p < g_base + HDR || p >= g_limit)
        return;

    b = (Block *)(void *)(p - HDR);
    if (!(b->size & F_ALLOC))
        return; /* not the start of an allocated block */

    total = blk_size(b);
    prev_alloc = (b->size & F_PREV) ? 1 : 0;
    start = b;

    nb = next_of(b);
    if (nb && !(nb->size & F_ALLOC)) {
        list_pop(nb);
        total += blk_size(nb);
    }

    if (!prev_alloc && b->prev_size != 0 &&
        (size_t)((unsigned char *)b - g_base) >= b->prev_size) {
        Block *pb = (Block *)(void *)((unsigned char *)b - b->prev_size);
        if (!(pb->size & F_ALLOC)) {
            list_pop(pb);
            total += blk_size(pb);
            prev_alloc = (pb->size & F_PREV) ? 1 : 0;
            start = pb;
        }
    }

    make_free(start, total, prev_alloc);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *p = (unsigned char *)ptr;
    Block *b;
    Block *nb;
    size_t need;
    size_t total;
    size_t cap;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (!g_init)
        return NULL;
    if (p < g_base + HDR || p >= g_limit)
        return NULL;

    b = (Block *)(void *)(p - HDR);
    if (!(b->size & F_ALLOC))
        return NULL;

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    need = norm_size(new_size);
    if (need == 0 || need > (size_t)(g_limit - g_base))
        return NULL;

    total = blk_size(b);
    cap = total - HDR;

    if (need <= cap) {
        /* Shrink in place; release a tail only when it is a usable block. */
        size_t rest = cap - need;
        if (rest >= MIN_BLK) {
            size_t newtotal = HDR + need;
            Block *tail = (Block *)(void *)((unsigned char *)b + newtotal);
            Block *nn;

            b->size = newtotal | F_ALLOC | (b->size & F_PREV);
            tail->prev_size = newtotal;
            tail->size = rest | F_PREV;
            nn = (Block *)(void *)((unsigned char *)tail + rest);
            if ((unsigned char *)nn < g_limit && !(nn->size & F_ALLOC)) {
                list_pop(nn);
                tail->size = (rest + blk_size(nn)) | F_PREV;
            }
            list_push(tail);
        }
        return ptr;
    }

    /* Grow in place if the following block is free and large enough. */
    nb = next_of(b);
    if (nb && !(nb->size & F_ALLOC) && cap + blk_size(nb) >= need) {
        size_t nbsz = blk_size(nb);
        size_t joined = total + nbsz;
        size_t used = HDR + need;
        size_t rest;
        Block *nn;

        list_pop(nb);
        if (joined - used != 0 && joined - used < MIN_BLK)
            used = joined;
        rest = joined - used;

        b->size = used | F_ALLOC | (b->size & F_PREV);
        if (rest != 0) {
            Block *tail = (Block *)(void *)((unsigned char *)b + used);
            tail->prev_size = used;
            tail->size = rest | F_PREV;
            nn = (Block *)(void *)((unsigned char *)tail + rest);
            if ((unsigned char *)nn < g_limit && !(nn->size & F_ALLOC)) {
                list_pop(nn);
                tail->size = (rest + blk_size(nn)) | F_PREV;
            }
            list_push(tail);
        } else {
            nn = (Block *)(void *)((unsigned char *)b + used);
            if ((unsigned char *)nn < g_limit) {
                nn->prev_size = used;
                nn->size |= F_PREV;
            }
        }
        return ptr;
    }

    /* Otherwise move the contents to a fresh block. */
    {
        void *fresh = alloc_impl(new_size, ALIGN_UNIT);
        if (fresh == NULL)
            return NULL;
        memcpy(fresh, ptr, cap);
        allocator_free(ptr);
        return fresh;
    }
}
