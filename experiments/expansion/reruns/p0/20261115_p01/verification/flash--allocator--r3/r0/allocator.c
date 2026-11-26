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

#define HDR      ((size_t)sizeof(Block))
#define F_ALLOC  ((size_t)1)
#define F_PREV   ((size_t)2)
#define F_MASK   ((size_t)3)

/* Smallest block that can hold a header plus both free-list links. */
#define MIN_BLK  (((HDR + 2 * sizeof(FreeNode) + ALIGN_UNIT - 1) / ALIGN_UNIT) * ALIGN_UNIT)

/* Every block must be able to turn into a free block on free(), so the
 * minimum payload is what is left of MIN_BLK after the header. */
#define MIN_PAYLOAD (((MIN_BLK - HDR) + ALIGN_UNIT - 1) & ~(ALIGN_UNIT - 1))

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
    if (n < MIN_PAYLOAD)
        n = MIN_PAYLOAD;
    if (n > SIZE_MAX - (ALIGN_UNIT - 1))
        return 0;
    return (n + ALIGN_UNIT - 1) & ~(ALIGN_UNIT - 1);
}

/*
 * Carve an aligned piece out of free block b (capacity cap). "gap" is the
 * distance from b's payload to the desired aligned payload; the chosen size
 * leaves enough room for the requested payload. When the leftover tail is
 * smaller than MIN_BLK it is absorbed into the allocation.
 *
 * "used" is measured from the start of b, so it must include the header of
 * the block that begins at b + gap: the returned block's total size is
 * HDR + need, not need.
 */
static void *carve(Block *b, size_t cap, size_t gap, size_t need)
{
    size_t used = gap + HDR + need;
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

    p = (unsigned char *)b;
    if (gap != 0) {
        make_free(b, gap, prev_alloc);
        p += gap;
        prev_alloc = 0;
    }
    t = (Block *)(void *)p;
    core = used - gap;
    t->size = core | F_ALLOC | (prev_alloc ? F_PREV : 0);
    /* t->prev_size is already correct: gap from list_push, or b's old value */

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

/*
 * Validate that ptr is the payload of a live allocated block.  Both boundary
 * tags of the block are cross-checked, so a stale header left inside a
 * coalesced free block (from a double free) or an arbitrary interior pointer
 * is rejected instead of being mistaken for a real block header.
 */
static Block *live_block(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    Block *b;
    Block *pb;
    Block *nb;
    size_t sz;

    if (!g_init || p == NULL)
        return NULL;
    if (p < g_base + HDR || p >= g_limit)
        return NULL;
    /* Every payload this allocator hands out is ALIGN_UNIT aligned; anything
     * else cannot be a block header and must not be dereferenced as one. */
    if (((uintptr_t)p & (ALIGN_UNIT - 1)) != 0)
        return NULL;

    b = (Block *)(void *)(p - HDR);
    sz = blk_size(b);
    if (!(b->size & F_ALLOC))
        return NULL;
    if (sz < HDR + ALIGN_UNIT || (sz & (ALIGN_UNIT - 1)))
        return NULL;
    if ((size_t)(g_limit - (unsigned char *)b) < sz)
        return NULL;

    /* Predecessor tag: prev_size names a real block ending exactly at b. */
    if (b->prev_size == 0) {
        if ((unsigned char *)b != g_base)
            return NULL;
    } else {
        if (b->prev_size & (ALIGN_UNIT - 1))
            return NULL;
        if ((size_t)((unsigned char *)b - g_base) < b->prev_size)
            return NULL;
        pb = (Block *)(void *)((unsigned char *)b - b->prev_size);
        if (blk_size(pb) != b->prev_size)
            return NULL;
        if (((pb->size & F_ALLOC) != 0) != ((b->size & F_PREV) != 0))
            return NULL;
    }

    /* Successor tag: the following block must agree that b is in use. */
    nb = (Block *)(void *)((unsigned char *)b + sz);
    if ((unsigned char *)nb < g_limit) {
        if (nb->prev_size != sz || !(nb->size & F_PREV))
            return NULL;
    }
    return b;
}

static void *alloc_impl(size_t size, size_t align)
{
    size_t need;
    FreeNode *node;

    if (!g_init)
        return NULL;
    if (size == 0)
        return NULL;
    /* Invalid alignments are rejected, not silently rounded: alignment must
     * be a power of two and a multiple of the machine word size. */
    if (align == 0 || (align & (align - 1)) != 0)
        return NULL;
    if (align % sizeof(void *) != 0)
        return NULL;
    if (align < ALIGN_UNIT)
        align = ALIGN_UNIT;
    if (align > (size_t)(g_limit - g_base))
        return NULL;

    need = norm_size(size);
    if (need == 0 || need > (size_t)(g_limit - g_base))
        return NULL;

    for (node = g_free; node != NULL; node = node->next) {
        Block *b = (Block *)(void *)((unsigned char *)node - HDR);
        size_t cap = blk_size(b);
        uintptr_t payload = (uintptr_t)((unsigned char *)b + HDR);
        uintptr_t addr = (payload + (uintptr_t)(align - 1)) & ~(uintptr_t)(align - 1);
        size_t gap = (size_t)(addr - payload);

        if (gap != 0 && gap < MIN_BLK) {
            addr += (uintptr_t)align;
            gap += align;
        }
        if (cap >= gap && cap - gap >= HDR + need)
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
    Block *b;
    Block *start;
    size_t total;
    int prev_alloc;
    Block *nb;

    b = live_block(ptr);
    if (b == NULL)
        return; /* NULL, foreign, interior or already-freed pointer */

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
    Block *b;
    Block *nb;
    size_t need;
    size_t total;
    size_t cap;

    if (ptr == NULL)
        return allocator_malloc(new_size);

    b = live_block(ptr);
    if (b == NULL)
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
