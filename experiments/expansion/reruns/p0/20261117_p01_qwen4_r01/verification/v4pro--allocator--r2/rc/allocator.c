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
 *
 * Invariant: two physically adjacent blocks are never both free.
 * Every path that produces a free block routes it through
 * release_block(), which coalesces with free neighbours and keeps
 * `usable` consistent with `total`, so the free list always describes
 * the true reusable space.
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

/* Mark b free and coalesce it with any free physical neighbours, then
 * put the resulting block on the free list.  b must NOT already be on
 * the list.  `usable` is always recomputed from `total` so a merged
 * block advertises its full contiguous capacity. */
static void release_block(Block *b)
{
    Block *n;
    b->in_use = 0;

    /* merge with the following block when it is free */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && !n->in_use) {
        list_remove(n);
        b->total += n->total;
    }

    /* merge with the preceding block when it is free */
    if ((unsigned char *)b > g_pool) {
        size_t prev_total = *(size_t *)((unsigned char *)b - FTR);
        if (prev_total >= block_total(0) &&
            (unsigned char *)b - prev_total >= g_pool) {
            Block *p = (Block *)((unsigned char *)b - prev_total);
            if (!p->in_use) {
                p->total += b->total;
                p->usable = p->total - HDR - FTR;
                set_footer(p);
                return; /* p stays in the free list, now spanning b */
            }
        }
    }

    b->usable = b->total - HDR - FTR;
    set_footer(b);
    list_insert(b);
}

/* Carve in-use block b down to `want` usable bytes, returning the
 * remainder (if any) to the free list via release_block().  b must be
 * marked in_use and removed from the free list by the caller. */
static void shrink_to(Block *b, size_t want)
{
    size_t need = block_total(want);
    if (b->total >= need + SPLIT_MIN) {
        Block *rest = (Block *)((unsigned char *)b + need);
        rest->total  = b->total - need;
        rest->in_use = 0;
        b->total  = need;
        b->usable = need - HDR - FTR;
        set_footer(b);
        release_block(rest);
    } else {
        b->usable = b->total - HDR - FTR;
        set_footer(b);
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start = align_up((size_t)(uintptr_t)pool, ALIGNMENT);
    uintptr_t end   = (uintptr_t)pool + pool_bytes;
    size_t    region;

    g_pool = g_pool_end = NULL;
    g_free = NULL;

    if (start >= end)
        return;
    region = (size_t)(end - start) & ~(size_t)(ALIGNMENT - 1u);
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
    size_t want;

    if (size == 0 || !g_pool)
        return NULL;
    if (size > (size_t)(g_pool_end - g_pool))
        return NULL; /* cannot fit; also guards align_up overflow */

    want = align_up(size, ALIGNMENT);
    if (want < 16u)
        want = 16u;

    for (b = g_free; b; b = b->next) {
        if (b->usable < want)
            continue;
        list_remove(b);
        b->in_use = 1;
        shrink_to(b, want);
        return (unsigned char *)b + HDR;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    Block *b;
    size_t want, need;

    if (!g_pool)
        return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void*) */
    if (alignment < sizeof(void *) ||
        (alignment & (alignment - 1u)) != 0 ||
        (alignment % sizeof(void *)) != 0)
        return NULL;
    if (size == 0)
        return NULL;
    if (size > (size_t)(g_pool_end - g_pool))
        return NULL;

    want = align_up(size, ALIGNMENT);
    if (want < 16u)
        want = 16u;
    need = block_total(want);

    for (b = g_free; b; b = b->next) {
        unsigned char *payload = (unsigned char *)b + HDR;
        /* gap to the next `alignment`-aligned address, overflow-free */
        size_t front =
            (size_t)((-(uintptr_t)payload) & (uintptr_t)(alignment - 1u));

        /* A leading gap too small to stand alone as a block would be
         * stranded; skip forward to the next aligned address that leaves
         * a splittable fragment instead of rejecting the whole block. */
        if (front != 0 && front < SPLIT_MIN) {
            if (alignment > b->total)
                continue;
            do {
                front += alignment;
            } while (front < SPLIT_MIN);
        }
        if (front > b->total || b->total - front < need)
            continue;

        list_remove(b);

        {
            unsigned char *aligned = payload + front;
            Block *nb = (Block *)(aligned - HDR); /* == b + front */
            size_t back = b->total - front - need;
            size_t nbtotal = need;

            if (back < SPLIT_MIN)
                nbtotal += back; /* absorb a too-small tail */

            nb->total  = nbtotal;
            nb->usable = nbtotal - HDR - FTR;
            nb->in_use = 1;
            set_footer(nb);

            /* leading fragment becomes its own free block */
            if (front != 0) {
                Block *f = b;
                f->total  = front;
                f->usable = front - HDR - FTR;
                f->in_use = 0;
                set_footer(f);
                release_block(f);
            }
            /* trailing remainder, when large enough to stand alone */
            if (back >= SPLIT_MIN) {
                Block *r = (Block *)((unsigned char *)nb + need);
                r->total  = back;
                r->usable = back - HDR - FTR;
                r->in_use = 0;
                set_footer(r);
                release_block(r);
            }
            return aligned;
        }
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
    release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    Block *n;
    size_t want;
    void  *np;
    size_t copy;
    uintptr_t uptr;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_pool)
        return NULL;
    uptr = (uintptr_t)ptr;
    if (uptr < (uintptr_t)g_pool + HDR || uptr >= (uintptr_t)g_pool_end)
        return NULL;
    b = (Block *)(uptr - HDR);
    if (!b->in_use)
        return NULL;

    /* A request larger than the whole pool can never succeed; bail out
     * before touching the original block so it is left unchanged. */
    if (new_size > (size_t)(g_pool_end - g_pool))
        return NULL;

    want = align_up(new_size, ALIGNMENT);
    if (want < 16u)
        want = 16u;

    /* shrink in place */
    if (b->usable >= want) {
        shrink_to(b, want);
        return ptr;
    }

    /* grow in place using the following block, but only when the merge
     * actually satisfies the request (otherwise leave b untouched) */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && !n->in_use &&
        b->total + n->total >= block_total(want)) {
        list_remove(n);
        b->total += n->total;
        b->usable = b->total - HDR - FTR;
        set_footer(b);
        shrink_to(b, want);
        return ptr;
    }

    /* allocate elsewhere and copy; on failure the original is intact */
    np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    copy = b->usable < new_size ? b->usable : new_size;
    memmove(np, ptr, copy);
    allocator_free(ptr);
    return np;
}