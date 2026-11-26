/*
 * allocator.c -- a small boundary-tag allocator over a caller-provided pool.
 *
 * Layout: the pool is a contiguous sequence of blocks.  Each block starts
 * with a fixed-size header holding the block's total size (header included)
 * and the total size of the previous physical block.  The low bits of the
 * size word are free for flags; only bit 0 (in-use) is used, because all
 * block sizes are multiples of ALIGN.
 *
 * Free blocks additionally store next/prev pointers in their payload, so the
 * free blocks form a doubly linked list living entirely inside the pool.
 * Adjacent free blocks are coalesced eagerly on free and on realloc.
 *
 * No system allocator, no threads, no signals/atomics, no file I/O.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN       (2u * sizeof(size_t))          /* 16 on LP64, 8 on ILP32 */
#define HDR_SIZE    ((size_t)ALIGN)
#define MIN_BLOCK   ((size_t)(2u * ALIGN))         /* enough for 2 links */
#define USED_BIT    ((size_t)1u)
#define SIZE_MASK   ((size_t)~(size_t)(ALIGN - 1u))

typedef struct hdr {
    size_t size;   /* total bytes incl. header, plus USED_BIT when in use */
    size_t prev;   /* total size of previous physical block; 0 for first   */
} hdr_t;

typedef struct freelink {
    hdr_t *next;
    hdr_t *prev;
} freelink_t;

static unsigned char *g_lo;   /* first managed byte */
static unsigned char *g_hi;   /* one past last managed byte */
static hdr_t         *g_free; /* head of the free list */

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static size_t block_size(const hdr_t *b) { return b->size & SIZE_MASK; }

static int block_used(const hdr_t *b) { return (int)(b->size & USED_BIT); }

static void block_mark_used(hdr_t *b) { b->size |= USED_BIT; }

static void block_mark_free(hdr_t *b) { b->size &= SIZE_MASK; }

static void *block_payload(hdr_t *b) { return (void *)((unsigned char *)b + HDR_SIZE); }

static hdr_t *payload_header(void *p) { return (hdr_t *)((unsigned char *)p - HDR_SIZE); }

static freelink_t *free_links(hdr_t *b) { return (freelink_t *)block_payload(b); }

static size_t round_up(size_t n, size_t a)
{
    return (n + (a - 1u)) & ~(a - 1u);
}

/* Zero is invalid; check both rounding and header addition before either. */
static size_t allocation_need(size_t size)
{
    size_t need;

    if (size == 0 || size > SIZE_MAX - HDR_SIZE - (ALIGN - 1u))
        return 0;
    need = HDR_SIZE + round_up(size, ALIGN);
    return need < MIN_BLOCK ? MIN_BLOCK : need;
}

/* ------------------------------------------------------------------ */
/* free list                                                           */
/* ------------------------------------------------------------------ */

static void free_list_insert(hdr_t *b)
{
    freelink_t *l = free_links(b);
    l->prev = NULL;
    l->next = g_free;
    if (g_free)
        free_links(g_free)->prev = b;
    g_free = b;
}

static void free_list_remove(hdr_t *b)
{
    freelink_t *l = free_links(b);
    if (l->prev)
        free_links(l->prev)->next = l->next;
    else
        g_free = l->next;
    if (l->next)
        free_links(l->next)->prev = l->prev;
    l->next = NULL;
    l->prev = NULL;
}

/* ------------------------------------------------------------------ */
/* physical neighbours                                                 */
/* ------------------------------------------------------------------ */

static hdr_t *next_phys(const hdr_t *b)
{
    const unsigned char *n = (const unsigned char *)b + block_size(b);
    if (n >= g_hi)
        return NULL;
    return (hdr_t *)(uintptr_t)n;
}

static hdr_t *prev_phys(const hdr_t *b)
{
    if (b->prev == 0)
        return NULL;
    if (b->prev > (size_t)((const unsigned char *)b - g_lo))
        return NULL;
    return (hdr_t *)((unsigned char *)b - b->prev);
}

/* Basic sanity check on a header that is supposed to be inside the pool. */
static int block_valid(const hdr_t *b)
{
    const unsigned char *p = (const unsigned char *)b;
    size_t s;

    if (!g_lo || !g_hi)
        return 0;
    if (p < g_lo || p >= g_hi || (size_t)(g_hi - p) < HDR_SIZE)
        return 0;
    s = block_size(b);
    if (s < MIN_BLOCK || (s % ALIGN) != 0)
        return 0;
    if (s > (size_t)(g_hi - p))
        return 0;
    return 1;
}

/* Split b (removed from the free list or in use) so that it keeps exactly
 * `need` bytes.  The tail becomes a free block.  Nothing changes if the
 * remainder would be smaller than MIN_BLOCK. */
static void split_block(hdr_t *b, size_t need)
{
    size_t bsz = block_size(b);
    hdr_t *tail;
    hdr_t *after;
    size_t rest;

    if (bsz <= need)
        return;
    rest = bsz - need;
    if (rest < MIN_BLOCK)
        return;

    tail = (hdr_t *)((unsigned char *)b + need);
    tail->size = rest;
    tail->prev = need;

    b->size = (b->size & USED_BIT) | need;

    after = next_phys(tail);
    while (after && !block_used(after)) {
        free_list_remove(after);
        tail->size += block_size(after);
        after = next_phys(tail);
    }
    if (after)
        after->prev = block_size(tail);

    free_list_insert(tail);
}

/* ------------------------------------------------------------------ */
/* core allocation                                                     */
/* ------------------------------------------------------------------ */

/* Allocate `size` bytes with payload aligned to ALIGN. */
static void *alloc_core(size_t size)
{
    hdr_t *b;
    size_t need = allocation_need(size);

    if (!g_lo || !need)
        return NULL;

    for (b = g_free; b; b = free_links(b)->next) {
        if (!block_valid(b))
            return NULL;
        if (block_size(b) >= need) {
            free_list_remove(b);
            split_block(b, need);
            block_mark_used(b);
            return block_payload(b);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base;
    uintptr_t start;
    size_t lost;
    size_t avail;
    hdr_t *b;

    g_lo = NULL;
    g_hi = NULL;
    g_free = NULL;

    if (!pool || pool_bytes < MIN_BLOCK)
        return;

    base = (uintptr_t)pool;
    if (base > UINTPTR_MAX - (ALIGN - 1u) || pool_bytes > UINTPTR_MAX - base)
        return;
    start = (base + (uintptr_t)(ALIGN - 1u)) & ~(uintptr_t)(ALIGN - 1u);
    lost = (size_t)(start - base);
    if (pool_bytes <= lost)
        return;
    avail = pool_bytes - lost;
    avail &= ~(size_t)(ALIGN - 1u);
    if (avail < MIN_BLOCK)
        return;

    g_lo = (unsigned char *)start;
    g_hi = g_lo + avail;

    b = (hdr_t *)(void *)g_lo;
    b->size = avail;
    b->prev = 0;
    free_list_insert(b);
}

void *allocator_malloc(size_t size)
{
    return alloc_core(size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    hdr_t *b;
    size_t need = allocation_need(size);

    if (!alignment || (alignment & (alignment - 1u)) != 0 ||
        alignment % sizeof(void *) != 0 || !g_lo || !need)
        return NULL;
    if (alignment <= ALIGN)
        return alloc_core(size);

    for (b = g_free; b; b = free_links(b)->next) {
        size_t front;
        size_t bsz;
        uintptr_t payload;
        hdr_t *res;

        if (!block_valid(b))
            return NULL;

        /* Compute padding without rounding an address past UINTPTR_MAX. */
        payload = (uintptr_t)block_payload(b);
        front = (size_t)((alignment - (payload & (alignment - 1u))) &
                         (alignment - 1u));
        if (front && front < MIN_BLOCK) {
            if (alignment > SIZE_MAX - front)
                continue;
            front += alignment;
        }
        bsz = block_size(b);
        if (front > bsz || need > bsz - front)
            continue;

        free_list_remove(b);
        res = b;
        if (front) {
            res = (hdr_t *)((unsigned char *)b + front);
            res->size = bsz - front;
            res->prev = front;
            b->size = front;
            free_list_insert(b);
            {
                hdr_t *after = next_phys(res);
                if (after)
                    after->prev = block_size(res);
            }
        }
        split_block(res, need);
        block_mark_used(res);
        return block_payload(res);
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    hdr_t *b;
    hdr_t *nb;
    hdr_t *pb;

    if (!ptr || !g_lo)
        return;
    if ((unsigned char *)ptr < g_lo + HDR_SIZE || (unsigned char *)ptr >= g_hi)
        return;

    b = payload_header(ptr);
    if (!block_valid(b))
        return;
    if (!block_used(b))
        return; /* already free: ignore rather than corrupt the heap */

    block_mark_free(b);

    /* Coalesce forward. */
    nb = next_phys(b);
    while (nb && !block_used(nb)) {
        hdr_t *nn;
        free_list_remove(nb);
        b->size = block_size(b) + block_size(nb);
        nn = next_phys(b);
        if (nn)
            nn->prev = block_size(b);
        nb = nn;
    }

    /* Coalesce backward. */
    pb = prev_phys(b);
    if (pb && !block_used(pb)) {
        hdr_t *nn;
        free_list_remove(pb);
        pb->size = block_size(pb) + block_size(b);
        nn = next_phys(pb);
        if (nn)
            nn->prev = block_size(pb);
        b = pb;
    }

    free_list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    hdr_t *b;
    size_t old_payload;
    size_t need;

    if (!ptr)
        return alloc_core(new_size);
    if (!g_lo)
        return NULL;
    if ((unsigned char *)ptr < g_lo + HDR_SIZE || (unsigned char *)ptr >= g_hi)
        return NULL;

    b = payload_header(ptr);
    if (!block_valid(b) || !block_used(b))
        return NULL;

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    need = allocation_need(new_size);
    if (!need)
        return NULL;

    old_payload = block_size(b) - HDR_SIZE;

    if (need <= block_size(b)) {
        /* Shrink in place; release an oversized tail. */
        split_block(b, need);
        return ptr;
    }

    /* Try to grow in place by absorbing contiguous free blocks. */
    {
        hdr_t *f = next_phys(b);
        size_t total = block_size(b);

        while (f && !block_used(f)) {
            total += block_size(f);
            f = next_phys(f);
        }

        if (total >= need) {
            hdr_t *g;
            size_t want = need;

            g = next_phys(b);
            while (g && !block_used(g)) {
                hdr_t *gn = next_phys(g);
                free_list_remove(g);
                g = gn;
            }

            if (total - want < MIN_BLOCK)
                want = total;

            if (want < total) {
                hdr_t *tail = (hdr_t *)((unsigned char *)b + want);
                hdr_t *after;
                tail->size = total - want;
                tail->prev = want;
                b->size = want; /* used flag cleared for now */
                after = (hdr_t *)((unsigned char *)tail + block_size(tail));
                if ((unsigned char *)after < g_hi)
                    after->prev = block_size(tail);
                free_list_insert(tail);
            } else {
                hdr_t *after;
                b->size = total;
                after = (hdr_t *)((unsigned char *)b + total);
                if ((unsigned char *)after < g_hi)
                    after->prev = total;
            }
            block_mark_used(b);
            return ptr;
        }
    }

    /* Fall back to allocate-copy-free. */
    {
        void *np = alloc_core(new_size);
        size_t copy;
        if (!np)
            return NULL;
        copy = old_payload < new_size ? old_payload : new_size;
        memcpy(np, ptr, copy);
        allocator_free(ptr);
        return np;
    }
}
