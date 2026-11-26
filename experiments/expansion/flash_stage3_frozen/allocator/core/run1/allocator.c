/*
 * allocator.c - fixed-pool allocator with boundary tags, an explicit free
 * list, address-ordered coalescing and aligned allocation.
 *
 * Layout of every block (all sizes are multiples of ALIGN_UNIT):
 *
 *   +----------------+--------------------------+----------------+
 *   | header (size_t)|   payload (usable bytes) | footer(size_t) |
 *   +----------------+--------------------------+----------------+
 *
 * The low bit of the header word marks the block as allocated. The footer
 * duplicates the size so the block preceding a given block can be located.
 * Free blocks additionally store a doubly linked list node (next/prev) in
 * the first 2*sizeof(void*) bytes of their payload.
 *
 * No system allocator, no threads, no atomics: all state lives in the pool
 * or in the fixed statics below.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_UNIT ((size_t)8)
#define HDR        ((size_t)8) /* header word size */
#define FTR        ((size_t)8) /* footer word size */
#define MIN_BLOCK  ((size_t)(HDR + 2 * sizeof(void *) + FTR))
#define ALLOC_BIT  ((size_t)1)

typedef struct FreeNode {
    struct FreeNode *next;
    struct FreeNode *prev;
} FreeNode;

static unsigned char *g_base;     /* first byte of the managed heap */
static unsigned char *g_end;      /* one past the last managed byte */
static FreeNode *g_head;          /* free list head (unordered) */
static int g_ready;

/* ------------------------------------------------------------------ */
/* Raw word access (memcpy keeps the accesses strictly conforming).    */
/* ------------------------------------------------------------------ */

static size_t ldw(const unsigned char *p)
{
    size_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void stw(unsigned char *p, size_t v)
{
    memcpy(p, &v, sizeof v);
}

/* ------------------------------------------------------------------ */
/* Block header/footer helpers.                                        */
/* ------------------------------------------------------------------ */

static size_t block_size(const unsigned char *b)
{
    return ldw(b) & ~ALLOC_BIT;
}

static int block_is_alloc(const unsigned char *b)
{
    return (int)(ldw(b) & ALLOC_BIT);
}

static void set_block(unsigned char *b, size_t size, int alloc)
{
    stw(b, size | (alloc ? ALLOC_BIT : (size_t)0));
    stw(b + size - FTR, size);
}

/* Is b a plausible block start inside the heap with a consistent header? */
static int block_header_valid(const unsigned char *b)
{
    uintptr_t base;
    uintptr_t end;
    uintptr_t bb;
    size_t sz;

    if (!g_ready) {
        return 0;
    }
    base = (uintptr_t)g_base;
    end = (uintptr_t)g_end;
    bb = (uintptr_t)b;
    if (bb < base || bb > end || end - bb < HDR) {
        return 0;
    }
    if (((bb - base) % ALIGN_UNIT) != 0) {
        return 0;
    }
    sz = block_size(b);
    if (sz < MIN_BLOCK || (sz % ALIGN_UNIT) != 0) {
        return 0;
    }
    if (sz > end - bb) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Free list primitives.  A node lives at block + HDR.                 */
/* ------------------------------------------------------------------ */

static FreeNode *nd_next(FreeNode *n)
{
    FreeNode *v;
    memcpy(&v, (unsigned char *)n, sizeof v);
    return v;
}

static FreeNode *nd_prev(FreeNode *n)
{
    FreeNode *v;
    memcpy(&v, (unsigned char *)n + sizeof(void *), sizeof v);
    return v;
}

static void nd_set(FreeNode *n, FreeNode *next, FreeNode *prev)
{
    memcpy((unsigned char *)n, &next, sizeof next);
    memcpy((unsigned char *)n + sizeof(void *), &prev, sizeof prev);
}

static unsigned char *node_block(FreeNode *n)
{
    return (unsigned char *)n - HDR;
}

static void fl_insert(unsigned char *b)
{
    FreeNode *n = (FreeNode *)(void *)(b + HDR);
    FreeNode *head = g_head;

    nd_set(n, head, (FreeNode *)0);
    if (head != (FreeNode *)0) {
        FreeNode *head_next = nd_next(head);
        nd_set(head, head_next, n);
    }
    g_head = n;
}

static void fl_remove(FreeNode *n)
{
    FreeNode *nx = nd_next(n);
    FreeNode *pv = nd_prev(n);

    if (pv != (FreeNode *)0) {
        FreeNode *pv_prev = nd_prev(pv);
        nd_set(pv, nx, pv_prev);
    } else {
        g_head = nx;
    }
    if (nx != (FreeNode *)0) {
        FreeNode *nx_next = nd_next(nx);
        nd_set(nx, nx_next, pv);
    }
    nd_set(n, (FreeNode *)0, (FreeNode *)0);
}

/* ------------------------------------------------------------------ */
/* Freeing with coalescing.                                            */
/* ------------------------------------------------------------------ */

static void insert_free(unsigned char *b, size_t size)
{
    unsigned char *nb;
    size_t psz;

    set_block(b, size, 0);

    /* Merge with the following block if it is free. */
    nb = b + size;
    if ((uintptr_t)nb < (uintptr_t)g_end && block_header_valid(nb) &&
        !block_is_alloc(nb)) {
        size_t nsz = block_size(nb);
        fl_remove((FreeNode *)(void *)(nb + HDR));
        size += nsz;
        set_block(b, size, 0);
    }

    /* Merge with the preceding block if it is free. */
    if ((uintptr_t)b >= (uintptr_t)g_base + FTR) {
        psz = ldw(b - FTR);
        if (psz >= MIN_BLOCK && (psz % ALIGN_UNIT) == 0 &&
            psz <= (size_t)((uintptr_t)b - (uintptr_t)g_base)) {
            unsigned char *pb = b - psz;
            if (block_header_valid(pb) && !block_is_alloc(pb) &&
                block_size(pb) == psz) {
                fl_remove((FreeNode *)(void *)(pb + HDR));
                size += psz;
                b = pb;
                set_block(b, size, 0);
            }
        }
    }

    fl_insert(b);
}

/* ------------------------------------------------------------------ */
/* Allocation out of one free block.                                   */
/* ------------------------------------------------------------------ */

static void *take_block(unsigned char *b, size_t need)
{
    size_t bsz = block_size(b);

    fl_remove((FreeNode *)(void *)(b + HDR));
    if (bsz - need >= MIN_BLOCK) {
        set_block(b, need, 1);
        insert_free(b + need, bsz - need);
    } else {
        set_block(b, bsz, 1);
    }
    return (void *)(b + HDR);
}

/* ------------------------------------------------------------------ */
/* Helpers.                                                            */
/* ------------------------------------------------------------------ */

static size_t round_up_align(size_t v)
{
    if (v > SIZE_MAX - (ALIGN_UNIT - 1)) {
        return 0;
    }
    return (v + (ALIGN_UNIT - 1)) & ~(ALIGN_UNIT - 1);
}

static int alignment_ok(size_t alignment)
{
    if (alignment < sizeof(void *)) {
        return 0;
    }
    if ((alignment % sizeof(void *)) != 0) {
        return 0;
    }
    if ((alignment & (alignment - 1)) != 0) {
        return 0;
    }
    return 1;
}

static size_t heap_span(void)
{
    if (!g_ready) {
        return 0;
    }
    return (size_t)((uintptr_t)g_end - (uintptr_t)g_base);
}

/* ------------------------------------------------------------------ */
/* Public API.                                                         */
/* ------------------------------------------------------------------ */

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start;
    uintptr_t aligned;
    size_t overhead;
    size_t usable;

    g_base = (unsigned char *)0;
    g_end = (unsigned char *)0;
    g_head = (FreeNode *)0;
    g_ready = 0;

    if (pool == (void *)0 || pool_bytes < MIN_BLOCK) {
        return;
    }

    start = (uintptr_t)pool;
    aligned = (start + (ALIGN_UNIT - 1)) & ~(uintptr_t)(ALIGN_UNIT - 1);
    if (aligned < start) {
        return;
    }
    overhead = (size_t)(aligned - start);
    if (overhead >= pool_bytes) {
        return;
    }
    usable = (pool_bytes - overhead) & ~(ALIGN_UNIT - 1);
    if (usable < MIN_BLOCK) {
        return;
    }

    g_base = (unsigned char *)aligned;
    g_end = g_base + usable;

    set_block(g_base, usable, 0);
    fl_insert(g_base);
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    size_t use;
    size_t total;
    size_t span;
    FreeNode *n;

    if (!g_ready || size == 0) {
        return (void *)0;
    }
    span = heap_span();
    if (size > span) {
        return (void *)0;
    }
    use = round_up_align(size);
    if (use == 0) {
        return (void *)0;
    }
    total = HDR + use + FTR;
    if (total < MIN_BLOCK) {
        total = MIN_BLOCK;
    }
    if (total > span) {
        return (void *)0;
    }

    for (n = g_head; n != (FreeNode *)0; n = nd_next(n)) {
        unsigned char *b = node_block(n);
        if (block_size(b) >= total) {
            return take_block(b, total);
        }
    }
    return (void *)0;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t use;
    size_t total;
    size_t span;
    FreeNode *n;

    if (!g_ready || size == 0 || !alignment_ok(alignment)) {
        return (void *)0;
    }
    span = heap_span();
    if (size > span) {
        return (void *)0;
    }
    use = round_up_align(size);
    if (use == 0) {
        return (void *)0;
    }
    total = HDR + use + FTR;
    if (total < MIN_BLOCK) {
        total = MIN_BLOCK;
    }

    for (n = g_head; n != (FreeNode *)0; n = nd_next(n)) {
        unsigned char *b = node_block(n);
        size_t bsz = block_size(b);
        unsigned char *bend = b + bsz;
        uintptr_t p = (uintptr_t)(b + HDR);

        p = (p + (uintptr_t)(alignment - 1)) & ~(uintptr_t)(alignment - 1);

        for (;;) {
            unsigned char *ab;
            size_t front;
            size_t avail;

            if (p < (uintptr_t)(b + HDR)) {
                break; /* wrapped around */
            }
            ab = (unsigned char *)p - HDR;
            front = (size_t)((uintptr_t)ab - (uintptr_t)b);
            if (front > bsz) {
                break; /* no aligned position left inside this block */
            }
            if (front != 0 && front < MIN_BLOCK) {
                p += alignment; /* front padding too small, shift forward */
                continue;
            }
            avail = (size_t)((uintptr_t)bend - (uintptr_t)ab);
            if ((uintptr_t)ab > (uintptr_t)bend || avail < total) {
                break;
            }

            /* This block can host the request: carve it up. */
            fl_remove(n);
            if (avail - total >= MIN_BLOCK) {
                set_block(ab, total, 1);
                insert_free(ab + total, avail - total);
            } else {
                set_block(ab, avail, 1);
            }
            if (front >= MIN_BLOCK) {
                insert_free(b, front);
            }
            return (void *)(ab + HDR);
        }
    }
    return (void *)0;
}

void allocator_free(void *ptr)
{
    unsigned char *b;

    if (ptr == (void *)0 || !g_ready) {
        return;
    }
    b = (unsigned char *)ptr - HDR;
    if (!block_header_valid(b) || !block_is_alloc(b)) {
        return; /* not one of our live blocks: ignore */
    }
    insert_free(b, block_size(b));
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *b;
    size_t bsz;
    size_t cap;
    size_t use;
    size_t need;

    if (ptr == (void *)0) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return (void *)0;
    }
    if (!g_ready) {
        return (void *)0;
    }

    b = (unsigned char *)ptr - HDR;
    if (!block_header_valid(b) || !block_is_alloc(b)) {
        return (void *)0;
    }

    bsz = block_size(b);
    cap = bsz - HDR - FTR;

    if (new_size > heap_span()) {
        return (void *)0;
    }
    use = round_up_align(new_size);
    if (use == 0) {
        return (void *)0;
    }
    need = HDR + use + FTR;
    if (need < MIN_BLOCK) {
        need = MIN_BLOCK;
    }

    if (use <= cap) {
        /* Shrink in place; optionally split off a tail block.  The head
         * block must never fall below MIN_BLOCK. */
        if (cap >= need && cap - need >= MIN_BLOCK) {
            set_block(b, need, 1);
            insert_free(b + need, bsz - need);
        }
        return ptr;
    }

    /* Try to grow in place by absorbing following free blocks. */
    {
        unsigned char *cur = b + bsz;
        size_t acc = bsz;
        int enough = 0;

        while ((uintptr_t)cur < (uintptr_t)g_end && block_header_valid(cur) &&
               !block_is_alloc(cur)) {
            size_t ns = block_size(cur);
            acc += ns;
            if (acc >= need) {
                enough = 1;
                break;
            }
            cur += ns;
        }

        if (enough) {
            size_t total = bsz;
            unsigned char *q = b + bsz;

            while (total < need) {
                size_t ns = block_size(q);
                fl_remove((FreeNode *)(void *)(q + HDR));
                total += ns;
                q += ns;
            }
            if (total - need >= MIN_BLOCK) {
                set_block(b, need, 1);
                insert_free(b + need, total - need);
            } else {
                set_block(b, total, 1);
            }
            return ptr;
        }
    }

    /* Move to a new block; on failure the original stays untouched. */
    {
        void *np = allocator_malloc(new_size);
        if (np == (void *)0) {
            return (void *)0;
        }
        {
            size_t copy = cap < new_size ? cap : new_size;
            memcpy(np, ptr, copy);
        }
        allocator_free(ptr);
        return np;
    }
}
