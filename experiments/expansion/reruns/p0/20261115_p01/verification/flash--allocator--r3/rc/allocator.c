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
 * Block sizes are always multiples of ALIGN_UNIT and every block start is
 * therefore ALIGN_UNIT aligned.  A block of total size N provides exactly
 * N - HDR usable payload bytes at (block + HDR): an allocation of `size`
 * bytes always obtains a block whose total size is at least HDR + size.
 *
 * Free blocks keep their payload at the same offset as an allocated block
 * would, so headers sit immediately in front of user pointers and every block
 * is a boundary tag. Free blocks additionally store next/prev list links at
 * the start of their payload; MIN_BLK is large enough to hold both.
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

/* Smallest block that can hold a header plus a free node (both list links). */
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

/* Physical successor of b, or NULL when b is the last block in the pool. */
static Block *next_of(Block *b)
{
    unsigned char *n = (unsigned char *)b + blk_size(b);
    if (n < g_base || n >= g_limit)
        return NULL;
    return (Block *)(void *)n;
}

/* Store b's total size in its physical successor and set that successor's
 * "previous block is allocated" bit from `allocated`.  b's size must already
 * be final. */
static void link_next(Block *b, int allocated)
{
    unsigned char *p = (unsigned char *)b + blk_size(b);

    if (p >= g_base && p < g_limit) {
        Block *n = (Block *)(void *)p;
        n->prev_size = blk_size(b);
        if (allocated)
            n->size |= F_PREV;
        else
            n->size &= ~F_PREV;
    }
}

static void list_push(Block *b)
{
    FreeNode *n = node_of(b);
    n->prev = NULL;
    n->next = g_free;
    if (g_free)
        g_free->prev = n;
    g_free = n;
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
 * physically before b (1 when b is the first block or follows a used block).
 * b->prev_size is already correct for b's physical position. */
static void make_free(Block *b, size_t total, int prev_allocated)
{
    b->size = total | (prev_allocated ? F_PREV : 0);
    list_push(b);
    link_next(b, 0);
}

/* Total block size required to hold `size` usable bytes, or 0 when the
 * request is empty or cannot be represented. */
static size_t req_total(size_t size)
{
    size_t payload;

    if (size == 0)
        return 0;
    if (size > SIZE_MAX - (ALIGN_UNIT - 1))
        return 0;
    payload = (size + (ALIGN_UNIT - 1)) & ~(ALIGN_UNIT - 1);
    if (payload > SIZE_MAX - HDR)
        return 0;
    return payload + HDR;
}

/*
 * Carve an aligned piece out of free block b (total size cap). "gap" is the
 * distance from b's header to the desired block header; need is the block's
 * total size.  A leftover tail smaller than MIN_BLK is absorbed so that no
 * unusable free block is created.
 */
static void *carve(Block *b, size_t cap, size_t gap, size_t need)
{
    size_t rest = cap - gap - need;
    int prev_alloc = (b->size & F_PREV) ? 1 : 0;
    unsigned char *taddr = (unsigned char *)b + gap;
    Block *t = (Block *)(void *)taddr;
    size_t tsize = need;

    if (rest != 0 && rest < MIN_BLK) {
        tsize += rest;
        rest = 0;
    }

    list_pop(b);

    if (gap != 0) {
        /* Front piece stays at b's address and remains free. */
        b->size = gap | (prev_alloc ? F_PREV : 0);
        list_push(b);
        t->prev_size = gap;
        t->size = tsize | F_ALLOC; /* predecessor b is free */
    } else {
        t->prev_size = b->prev_size;
        t->size = tsize | F_ALLOC | (prev_alloc ? F_PREV : 0);
    }

    if (rest != 0) {
        Block *tail = (Block *)(void *)((unsigned char *)t + tsize);
        unsigned char *after = (unsigned char *)tail + rest;

        tail->prev_size = tsize;
        tail->size = rest | F_PREV;
        if (after < g_limit) {
            Block *n = (Block *)(void *)after;
            if (!(n->size & F_ALLOC)) {
                list_pop(n);
                tail->size = (rest + blk_size(n)) | F_PREV;
            }
        }
        list_push(tail);
        link_next(tail, 0);
    } else {
        link_next(t, 1);
    }

    return (void *)((unsigned char *)t + HDR);
}

static void *alloc_impl(size_t size, size_t alignment)
{
    size_t need;
    size_t align;
    size_t span;
    FreeNode *node;

    if (!g_init)
        return NULL;
    if (size == 0)
        return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void *). */
    if (alignment == 0)
        return NULL;
    if ((alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;

    align = alignment;
    if (align < ALIGN_UNIT)
        align = ALIGN_UNIT; /* block payloads are already ALIGN_UNIT aligned */

    span = (size_t)(g_limit - g_base);
    if (align > span)
        return NULL;

    need = req_total(size);
    if (need == 0 || need > span)
        return NULL;

    for (node = g_free; node != NULL; node = node->next) {
        Block *b = (Block *)(void *)((unsigned char *)node - HDR);
        size_t cap = blk_size(b);
        unsigned char *payload = (unsigned char *)b + HDR;
        uintptr_t addr;
        size_t gap;

        if ((uintptr_t)payload > UINTPTR_MAX - ((uintptr_t)align - 1))
            continue;
        addr = ((uintptr_t)payload + ((uintptr_t)align - 1)) &
               ~((uintptr_t)align - 1);
        gap = (size_t)(addr - (uintptr_t)payload);

        if (gap != 0 && gap < MIN_BLK) {
            addr += (uintptr_t)align;
            gap += align;
        }
        if (gap > cap)
            continue;
        if (cap - gap < need)
            continue;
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
    if ((uintptr_t)p < (uintptr_t)g_base + HDR || (uintptr_t)p >= (uintptr_t)g_limit)
        return;
    if (((uintptr_t)p & (ALIGN_UNIT - 1)) != 0)
        return; /* never returned by this allocator */

    b = (Block *)(void *)(p - HDR);
    if (!(b->size & F_ALLOC))
        return; /* not the start of an allocated block */

    total = blk_size(b);
    prev_alloc = (b->size & F_PREV) ? 1 : 0;
    start = b;

    /* Coalesce with the following free block. */
    nb = next_of(b);
    if (nb != NULL && !(nb->size & F_ALLOC)) {
        list_pop(nb);
        total += blk_size(nb);
    }

    /* Coalesce with the preceding free block. */
    if (!prev_alloc) {
        size_t back = b->prev_size;

        if (back != 0 && (size_t)((unsigned char *)b - g_base) >= back) {
            Block *pb = (Block *)(void *)((unsigned char *)b - back);

            if (!(pb->size & F_ALLOC)) {
                list_pop(pb);
                total += blk_size(pb);
                prev_alloc = (pb->size & F_PREV) ? 1 : 0;
                start = pb;
                /* b's header is now interior payload of the merged free
                 * block; clear it so a stale second free is rejected. */
                b->size = 0;
                b->prev_size = 0;
            }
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
    size_t bsize;
    size_t span;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (!g_init)
        return NULL;
    if ((uintptr_t)p < (uintptr_t)g_base + HDR || (uintptr_t)p >= (uintptr_t)g_limit)
        return NULL;
    if (((uintptr_t)p & (ALIGN_UNIT - 1)) != 0)
        return NULL; /* never returned by this allocator */

    b = (Block *)(void *)(p - HDR);
    if (!(b->size & F_ALLOC))
        return NULL;

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    span = (size_t)(g_limit - g_base);
    need = req_total(new_size);
    if (need == 0 || need > span)
        return NULL;

    bsize = blk_size(b);

    if (need <= bsize) {
        /* Shrink in place; release a tail only when it can be a real block. */
        size_t rest = bsize - need;

        if (rest >= MIN_BLK) {
            Block *tail = (Block *)(void *)((unsigned char *)b + need);
            unsigned char *after = (unsigned char *)tail + rest;

            b->size = need | F_ALLOC | (b->size & F_PREV);
            tail->prev_size = need;
            tail->size = rest | F_PREV;
            if (after < g_limit) {
                Block *n = (Block *)(void *)after;
                if (!(n->size & F_ALLOC)) {
                    list_pop(n);
                    tail->size = (rest + blk_size(n)) | F_PREV;
                }
            }
            list_push(tail);
            link_next(tail, 0);
        }
        return ptr;
    }

    /* Grow in place when the following block is free and large enough. */
    nb = next_of(b);
    if (nb != NULL && !(nb->size & F_ALLOC)) {
        size_t joined = bsize + blk_size(nb);

        if (joined >= need) {
            size_t rest;

            list_pop(nb);
            if (joined - need != 0 && joined - need < MIN_BLK)
                need = joined; /* absorb an unusably small tail */
            rest = joined - need;

            b->size = need | F_ALLOC | (b->size & F_PREV);
            if (rest != 0) {
                Block *tail = (Block *)(void *)((unsigned char *)b + need);
                unsigned char *after = (unsigned char *)tail + rest;

                tail->prev_size = need;
                tail->size = rest | F_PREV;
                if (after < g_limit) {
                    Block *n = (Block *)(void *)after;
                    if (!(n->size & F_ALLOC)) {
                        list_pop(n);
                        tail->size = (rest + blk_size(n)) | F_PREV;
                    }
                }
                list_push(tail);
                link_next(tail, 0);
            } else {
                link_next(b, 1);
            }
            return ptr;
        }
    }

    /* Otherwise move the contents to a fresh block.  On failure the original
     * block is left completely untouched. */
    {
        void *fresh = alloc_impl(new_size, ALIGN_UNIT);
        size_t copy;

        if (fresh == NULL)
            return NULL;
        copy = bsize - HDR; /* payload capacity of the old block */
        if (copy > new_size)
            copy = new_size;
        memcpy(fresh, ptr, copy);
        allocator_free(ptr);
        return fresh;
    }
}
