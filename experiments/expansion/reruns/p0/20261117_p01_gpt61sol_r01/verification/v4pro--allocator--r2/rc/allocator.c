/*
 * allocator.c - a small self-contained pool allocator.
 *
 * All bookkeeping lives inside the caller-provided pool plus a few
 * fixed statics owned by this module.  No system allocator, no
 * threads, no atomics, no file I/O.
 *
 * Block layout (every address is 16-byte aligned):
 *   [ Block header ][ payload: `usable` bytes ][ size_t footer ]
 * footer == block->total (total size of header+payload+footer).
 * total = align16(sizeof(Block) + payload_bytes + sizeof(size_t))
 */
#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct Block {
    size_t        usable;   /* bytes available to the caller */
    size_t        total;    /* size of this whole block, bytes */
    int           in_use;   /* 1 = handed out */
    size_t        pad;      /* keep sizeof(Block) a multiple of ALIGNMENT */
    struct Block *next;     /* free-list links (valid when free) */
    struct Block *prev;
} Block;

#define HDR       sizeof(Block)
#define FTR       sizeof(size_t)
#define ALIGNMENT 16u
#define SPLIT_MIN 80u

/* payloads must be ALIGNMENT-aligned whenever block starts are */
_Static_assert(sizeof(Block) % ALIGNMENT == 0,
               "Block header must be a multiple of ALIGNMENT");

static unsigned char *g_pool;     /* aligned start of the managed pool */
static unsigned char *g_pool_end; /* one past the last usable byte       */
static Block         *g_free;     /* head of the free list               */

static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static size_t block_total(size_t payload)
{
    if (payload > SIZE_MAX - HDR - FTR - (ALIGNMENT - 1u))
        return 0;
    return align_up(HDR + payload + FTR, ALIGNMENT);
}

/* Validate the request before rounding either payload or block size. */
static size_t request_total(size_t size)
{
    if (!size || size > SIZE_MAX - (ALIGNMENT - 1u))
        return 0;
    return block_total(align_up(size, ALIGNMENT));
}

static size_t *footer_of(Block *b)
{
    return (size_t *)((unsigned char *)b + b->total) - 1;
}

static void set_footer(Block *b)
{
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

/* Merge a free successor and keep the cached capacity in sync. */
static void merge_next(Block *b)
{
    unsigned char *end = (unsigned char *)b + b->total;
    if (end < g_pool_end) {
        Block *n = (Block *)end;
        if (!n->in_use) {
            list_remove(n);
            b->total += n->total;
        }
    }
    b->usable = b->total - HDR - FTR;
    set_footer(b);
}

/* Caller removes b from the free list before splitting it. */
static void shrink_to(Block *b, size_t want)
{
    size_t need = block_total(want);
    if (b->total - need >= SPLIT_MIN) {
        Block *rest = (Block *)((unsigned char *)b + need);
        rest->total  = b->total - need;
        rest->in_use = 0;
        b->total = need;
        merge_next(rest);
        list_insert(rest);
    }
    b->usable = b->total - HDR - FTR;
    set_footer(b);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base = (uintptr_t)pool;
    uintptr_t start;
    size_t skip;
    size_t region;

    g_pool = g_pool_end = NULL;
    g_free = NULL;
    if (!pool || pool_bytes > UINTPTR_MAX - base)
        return;
    skip = (size_t)((-(uintptr_t)base) & (ALIGNMENT - 1u));
    if (skip > pool_bytes)
        return;
    start = base + skip;
    region = (pool_bytes - skip) & ~(size_t)(ALIGNMENT - 1u);
    if (region < block_total(16u))
        return;

    g_pool     = (unsigned char *)start;
    g_pool_end = (unsigned char *)(start + region);

    Block *b = (Block *)g_pool;
    b->total  = region;
    b->usable = region - HDR - FTR;
    b->in_use = 0;
    b->next   = NULL;
    b->prev   = NULL;
    set_footer(b);
    g_free = b;
}

void *allocator_malloc(size_t size)
{
    Block *b;
    size_t need = request_total(size);
    size_t want;

    if (!need)
        return NULL;
    want = align_up(size, ALIGNMENT);

    for (b = g_free; b; b = b->next) {
        if (b->total < need)
            continue;
        list_remove(b);
        shrink_to(b, want);
        b->in_use = 1;
        return (unsigned char *)b + HDR;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    Block *b;
    size_t need = request_total(size);

    if (!need || alignment < sizeof(void *) ||
        alignment % sizeof(void *) != 0 ||
        (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (alignment < ALIGNMENT)
        alignment = ALIGNMENT;

    for (b = g_free; b; b = b->next) {
        unsigned char *payload = (unsigned char *)b + HDR;
        size_t front = (size_t)((-(uintptr_t)payload) & (alignment - 1u));
        unsigned char *aligned;

        /* Advance to the first aligned position leaving a viable prefix. */
        if (front != 0 && front < SPLIT_MIN) {
            size_t delta = SPLIT_MIN - front;
            size_t steps = delta / alignment + (delta % alignment != 0);
            if (steps > (SIZE_MAX - front) / alignment)
                continue;
            front += steps * alignment;
        }
        /* Check integer offsets before forming any out-of-pool pointers. */
        if (front > b->total || need > b->total - front)
            continue;
        aligned = payload + front;
        unsigned char *b_end = (unsigned char *)b + b->total;
        list_remove(b);

        /* leading fragment becomes its own free block */
        if (front != 0) {
            Block *f = b;
            f->total  = front;
            f->usable = front - HDR - FTR;
            f->in_use = 0;
            set_footer(f);
            list_insert(f);
        }

        Block *nb = (Block *)(aligned - HDR);
        nb->total  = need;
        nb->usable = need - HDR - FTR;
        nb->in_use = 1;
        set_footer(nb);

        /* trailing remainder: split it off, or absorb it */
        {
            size_t back =
                (size_t)(b_end - ((unsigned char *)nb + need));
            if (back >= SPLIT_MIN) {
                Block *r = (Block *)((unsigned char *)nb + need);
                r->total  = back;
                r->usable = back - HDR - FTR;
                r->in_use = 0;
                set_footer(r);
                list_insert(r);
            } else {
                nb->total += back;
                nb->usable = nb->total - HDR - FTR;
                set_footer(nb);
            }
        }

        return (unsigned char *)nb + HDR;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    Block *b;
    uintptr_t uptr;

    if (!ptr || !g_pool)
        return;
    uptr = (uintptr_t)ptr;
    if (uptr < (uintptr_t)g_pool + HDR || uptr >= (uintptr_t)g_pool_end)
        return;

    b = (Block *)(uptr - HDR);
    if (!b->in_use)
        return; /* already free or bogus pointer */
    b->in_use = 0;

    merge_next(b);

    /* merge with the preceding block when it is free */
    if ((unsigned char *)b > g_pool) {
        size_t prev_total = *(size_t *)((unsigned char *)b - FTR);
        if (prev_total <= (size_t)((unsigned char *)b - g_pool)) {
            Block *p = (Block *)((unsigned char *)b - prev_total);
            if (!p->in_use) {
                p->total += b->total;
                p->usable = p->total - HDR - FTR;
                set_footer(p);
                return; /* p stays in the free list */
            }
        }
    }

    list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    Block *n;
    size_t want;
    size_t need;
    void  *np;
    size_t copy;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    need = request_total(new_size);
    if (!need)
        return NULL;
    b    = (Block *)((unsigned char *)ptr - HDR);
    want = align_up(new_size, ALIGNMENT);

    /* shrink in place */
    if (b->usable >= want) {
        shrink_to(b, want);
        return ptr;
    }

    /* grow in place using the following block when it is free */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && !n->in_use &&
        need - b->total <= n->total) {
        /* Commit only after proving the combined space is sufficient. */
        merge_next(b);
        shrink_to(b, want);
        return ptr;
    }

    /* allocate elsewhere and copy */
    np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    copy = b->usable < new_size ? b->usable : new_size;
    memmove(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
