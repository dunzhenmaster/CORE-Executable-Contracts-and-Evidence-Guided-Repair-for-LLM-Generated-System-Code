#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into a chain of contiguous physical blocks.  Every
 * block starts with a header stored inside the pool, followed by its payload
 * area.  Headers carry boundary tags (total / prev_total) so adjacent free
 * blocks can be coalesced, and they also chain a doubly linked free list
 * used for first-fit allocation.
 *
 * All bookkeeping lives in this module's statics plus the pool itself; the
 * system allocator is never used.
 */

#define HDR_SIZE   80u
#define MIN_TAIL   88u /* smallest tail worth splitting off (header + 8) */
#define POOL_ALIGN 16u
#define MAGIC      0xA11C0DE5u
#define F_FREE     1u

struct hdr {
    size_t      total;      /* physical size of this block, header included */
    size_t      prev_total; /* physical size of the physically previous block */
    size_t      plen;       /* payload capacity that follows the header */
    size_t      user_off;   /* offset from payload start to the user pointer */
    size_t      usize;      /* user requested size */
    size_t      align;      /* alignment the user pointer was handed out with */
    size_t      flags;
    struct hdr *next_free;
    struct hdr *prev_free;
    size_t      magic;
};

static struct hdr *g_first;
static struct hdr *g_head;
static char       *g_end;
static int         g_ready;

static size_t round8(size_t v)
{
    return (v + 7u) & ~(size_t)7u;
}

static void fl_insert(struct hdr *b)
{
    b->flags |= F_FREE;
    b->prev_free = NULL;
    b->next_free = g_head;
    if (g_head)
        g_head->prev_free = b;
    g_head = b;
}

static void fl_remove(struct hdr *b)
{
    if (b->prev_free)
        b->prev_free->next_free = b->next_free;
    else
        g_head = b->next_free;
    if (b->next_free)
        b->next_free->prev_free = b->prev_free;
    b->next_free = NULL;
    b->prev_free = NULL;
}

static void reset_payload(struct hdr *b)
{
    b->user_off = 0;
    b->usize    = 0;
    b->align    = 8;
    b->magic    = MAGIC;
}

/* Locate the live block that handed out p, or NULL. */
static struct hdr *find_by_user(void *p)
{
    struct hdr *b = g_first;
    while (b && (char *)b < g_end) {
        if (!(b->flags & F_FREE) && b->magic == MAGIC &&
            (char *)b + HDR_SIZE + b->user_off == (char *)p)
            return b;
        b = (struct hdr *)((char *)b + b->total);
    }
    return NULL;
}

/* Absorb every physically following free block into b. */
static void merge_forward(struct hdr *b)
{
    for (;;) {
        struct hdr *nx = (struct hdr *)((char *)b + b->total);
        if ((char *)nx >= g_end || !(nx->flags & F_FREE))
            return;
        fl_remove(nx);
        b->total += nx->total;
        b->plen = b->total - HDR_SIZE;
        struct hdr *after = (struct hdr *)((char *)b + b->total);
        if ((char *)after < g_end)
            after->prev_total = b->total;
    }
}

/* Absorb the physically previous free block into b; b may move. */
static struct hdr *merge_backward(struct hdr *b)
{
    if (!b->prev_total)
        return b;
    struct hdr *pv = (struct hdr *)((char *)b - b->prev_total);
    if (!(pv->flags & F_FREE))
        return b;
    fl_remove(pv);
    pv->total += b->total;
    pv->plen = pv->total - HDR_SIZE;
    reset_payload(pv);
    struct hdr *after = (struct hdr *)((char *)pv + pv->total);
    if ((char *)after < g_end)
        after->prev_total = pv->total;
    return pv;
}

/*
 * Carve a free tail off b, keeping `keep` payload bytes in b.  The tail
 * becomes a free block and is inserted into the free list.
 */
static void carve_tail(struct hdr *b, size_t keep)
{
    size_t rest = b->plen - keep;
    struct hdr *r = (struct hdr *)((char *)b + HDR_SIZE + keep);

    r->total      = rest;
    r->prev_total = HDR_SIZE + keep;
    r->plen       = rest - HDR_SIZE;
    r->flags      = 0;
    reset_payload(r);

    struct hdr *after = (struct hdr *)((char *)r + r->total);
    if ((char *)after < g_end)
        after->prev_total = r->total;

    b->total = HDR_SIZE + keep;
    b->plen  = keep;

    fl_insert(r);
}

/* Take `needpay` payload bytes out of a free block f. */
static void *alloc_from(struct hdr *f, size_t needpay, size_t user_off,
                        size_t size, size_t alignment)
{
    fl_remove(f);

    if (f->plen - needpay >= MIN_TAIL)
        carve_tail(f, needpay);

    f->flags    &= ~F_FREE;
    f->user_off = user_off;
    f->usize    = size;
    f->align    = alignment;
    return (char *)f + HDR_SIZE + user_off;
}

static void *alloc_block(size_t alignment, size_t size, int aligned)
{
    size_t need = round8(size);

    for (struct hdr *f = g_head; f; f = f->next_free) {
        char  *p = (char *)f + HDR_SIZE;
        size_t off = 0;

        if (aligned) {
            size_t m = (size_t)((uintptr_t)p % alignment);
            off = m ? alignment - m : 0;
            if (off > SIZE_MAX - need)
                continue;
        }

        size_t needpay = off + need;
        if (f->plen < needpay)
            continue;

        return alloc_from(f, needpay, off, size, alignment);
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_first = NULL;
    g_head  = NULL;
    g_end   = NULL;
    g_ready = 0;

    if (!pool)
        return;

    uintptr_t raw  = (uintptr_t)pool;
    uintptr_t base = (raw + (POOL_ALIGN - 1u)) & ~(uintptr_t)(POOL_ALIGN - 1u);
    size_t skip = (size_t)(base - raw);
    if (skip >= pool_bytes)
        return;

    size_t total = (pool_bytes - skip) & ~(size_t)7u;
    if (total < HDR_SIZE + 8u)
        return;

    struct hdr *h = (struct hdr *)base;
    h->total      = total;
    h->prev_total = 0;
    h->plen       = total - HDR_SIZE;
    h->flags      = 0;
    reset_payload(h);

    g_first = h;
    g_end   = (char *)base + total;
    fl_insert(h);
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    if (!g_ready || size == 0)
        return NULL;
    if (size > SIZE_MAX - 8u)
        return NULL;
    return alloc_block(8, size, 0);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!g_ready)
        return NULL;
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    if (size == 0)
        return NULL;
    if (size > SIZE_MAX - 8u)
        return NULL;
    return alloc_block(alignment, size, 1);
}

void allocator_free(void *ptr)
{
    if (!g_ready || ptr == NULL)
        return;

    struct hdr *b = find_by_user(ptr);
    if (!b)
        return;

    b->flags |= F_FREE;
    b->plen = b->total - HDR_SIZE;
    reset_payload(b);

    merge_forward(b);
    b = merge_backward(b);
    fl_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (!g_ready)
        return NULL;
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    struct hdr *b = find_by_user(ptr);
    if (!b)
        return NULL;
    if (new_size > SIZE_MAX - 8u)
        return NULL;

    size_t old  = b->usize;
    size_t need = round8(new_size);
    size_t want = b->user_off + need;

    if (want <= b->plen) {
        /* shrink in place, releasing the unused tail */
        if (b->plen - want >= MIN_TAIL)
            carve_tail(b, want);
        b->usize = new_size;
        return ptr;
    }

    /* grow in place by absorbing the physically following free block */
    struct hdr *nx = (struct hdr *)((char *)b + b->total);
    if ((char *)nx < g_end && (nx->flags & F_FREE)) {
        size_t combined = b->total + nx->total;
        if (combined - HDR_SIZE >= want) {
            fl_remove(nx);
            b->total = combined;
            b->plen  = combined - HDR_SIZE;
            struct hdr *after = (struct hdr *)((char *)b + b->total);
            if ((char *)after < g_end)
                after->prev_total = b->total;
            b->usize = new_size;
            return ptr;
        }
    }

    void *np = (b->align > 8) ? allocator_aligned_alloc(b->align, new_size)
                              : allocator_malloc(new_size);
    if (!np)
        return NULL;

    memcpy(np, ptr, old < new_size ? old : new_size);
    allocator_free(ptr);
    return np;
}
