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
    return align_up(HDR + payload + FTR, ALIGNMENT);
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

/* Carve block b down to `want` usable bytes, returning the remainder
 * (if any) to the free list.  Caller must have removed b from the
 * list if b was free. */
static void shrink_to(Block *b, size_t want)
{
    size_t need = block_total(want);
    if (b->total >= need + SPLIT_MIN) {
        Block *rest = (Block *)((unsigned char *)b + need);
        rest->total  = b->total - need;
        rest->usable = rest->total - HDR - FTR;
        rest->in_use = 0;
        set_footer(rest);
        list_insert(rest);
        b->total = need;
    }
    b->usable = b->total - HDR - FTR;
    set_footer(b);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start = align_up((size_t)(uintptr_t)pool, ALIGNMENT);
    uintptr_t end   = (uintptr_t)pool + pool_bytes;
    size_t    region;

    if (start >= end) {
        g_pool = g_pool_end = NULL;
        g_free = NULL;
        return;
    }
    region = (size_t)(end - start) & ~(size_t)(ALIGNMENT - 1u);
    if (region < block_total(16u)) {
        g_pool = g_pool_end = NULL;
        g_free = NULL;
        return;
    }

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
    size_t want = align_up(size, ALIGNMENT);

    if (want < 16u)
        want = 16u;

    for (b = g_free; b; b = b->next) {
        if (b->usable < want)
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
    size_t want;

    if (alignment < ALIGNMENT || (alignment & (alignment - 1u)) != 0)
        return NULL;

    want = align_up(size, ALIGNMENT);
    if (want < 16u)
        want = 16u;

    for (b = g_free; b; b = b->next) {
        unsigned char *b_end   = (unsigned char *)b + b->total;
        unsigned char *payload = (unsigned char *)b + HDR;
        unsigned char *aligned =
            (unsigned char *)align_up((size_t)(uintptr_t)payload, alignment);
        size_t front = (size_t)(aligned - payload);
        size_t need  = block_total(want);

        if (front != 0 && front < SPLIT_MIN)
            continue; /* leading gap too small to split off */
        if ((size_t)(b_end - (aligned - HDR)) < need)
            continue; /* block too small after alignment */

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
    Block *n;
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

    /* merge with the following block when it is free */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && !n->in_use) {
        list_remove(n);
        b->total += n->total;
        set_footer(b);
    }

    /* merge with the preceding block when it is free */
    if ((unsigned char *)b > g_pool) {
        size_t prev_total = *(size_t *)((unsigned char *)b - FTR);
        if ((unsigned char *)b - prev_total >= g_pool) {
            Block *p = (Block *)((unsigned char *)b - prev_total);
            if (!p->in_use) {
                p->total += b->total;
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
    void  *np;
    size_t copy;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    b    = (Block *)((unsigned char *)ptr - HDR);
    want = align_up(new_size, ALIGNMENT);
    if (want < 16u)
        want = 16u;

    /* shrink in place */
    if (b->usable >= want) {
        shrink_to(b, want);
        return ptr;
    }

    /* grow in place using the following block when it is free */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && !n->in_use) {
        list_remove(n);
        b->total += n->total;
        b->usable = b->total - HDR - FTR;
        set_footer(b);
        if (b->usable >= want) {
            shrink_to(b, want);
            return ptr;
        }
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
