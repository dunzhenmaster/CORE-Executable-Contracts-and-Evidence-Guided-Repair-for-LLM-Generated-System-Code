/*
 * allocator.c - a small self-contained pool allocator.
 *
 * All bookkeeping lives inside the caller-provided pool plus a few
 * fixed statics owned by this module.  No system allocator, no
 * threads, no atomics, no file I/O.
 *
 * Block layout (every block starts ALIGNMENT-aligned):
 *   [ Block header ][ payload: `usable` bytes ][ size_t footer ]
 * footer == block->total (total size of header+payload+footer).
 *
 * Invariants maintained everywhere below:
 *   - block->total is a multiple of ALIGNMENT and at least MIN_BLOCK,
 *     so every following block header is ALIGNMENT-aligned as well;
 *   - block->usable == block->total - HDR - FTR, for free and live
 *     blocks alike (free-list merges must refresh it);
 *   - adjacent blocks tile their containing free region exactly, which
 *     lets free()/realloc() find neighbours from the footer alone.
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
/* Smallest legal total: header + footer rounded up to ALIGNMENT. */
#define MIN_BLOCK 64u

_Static_assert(sizeof(Block) % ALIGNMENT == 0,
               "Block header must be a multiple of ALIGNMENT");
_Static_assert(HDR + FTR <= MIN_BLOCK, "MIN_BLOCK is smaller than a header+footer");
_Static_assert(MIN_BLOCK % ALIGNMENT == 0, "MIN_BLOCK must be ALIGNMENT-aligned");

static unsigned char *g_pool;     /* aligned start of the managed pool */
static unsigned char *g_pool_end; /* one past the last managed byte     */
static Block         *g_free;     /* head of the free list              */

static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

static size_t block_total(size_t payload)
{
    return align_up(HDR + payload + FTR, ALIGNMENT);
}

/* Round a requested size up to a payload (a multiple of ALIGNMENT) and
 * to its whole block total.  Returns 0 when the request is zero or when
 * the arithmetic would overflow size_t; such a request can never be
 * satisfied by a real pool, so callers turn that into NULL. */
static int size_to_block(size_t size, size_t *payload, size_t *total)
{
    size_t want;

    if (size == 0)
        return 0;
    if (size > SIZE_MAX - (ALIGNMENT - 1u))
        return 0;

    want = align_up(size, ALIGNMENT);
    if (want > SIZE_MAX - (HDR + FTR + (ALIGNMENT - 1u)))
        return 0;

    *payload = want;
    *total   = block_total(want);
    return 1;
}

static size_t *footer_of(Block *b)
{
    return (size_t *)((unsigned char *)b + b->total) - 1;
}

static void set_footer(Block *b)
{
    *footer_of(b) = b->total;
}

/* `usable` always describes the current total; callers rely on it to
 * pick blocks and to copy data, so it must follow every total change. */
static void refresh_usable(Block *b)
{
    b->usable = b->total - HDR - FTR;
}

/* Cheap internal validity check for a candidate block header. */
static int block_valid(Block *b)
{
    uintptr_t start = (uintptr_t)b;
    uintptr_t end   = (uintptr_t)g_pool_end;

    if (!g_pool || start < (uintptr_t)g_pool || start >= end)
        return 0;
    if (b->total < HDR + FTR)
        return 0;
    if (b->total % ALIGNMENT != 0)
        return 0;
    if (b->total > end - start)
        return 0;
    /* Every block keeps its footer up to date, including live ones. */
    if (*footer_of(b) != b->total)
        return 0;
    return 1;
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

/* Carve block b down to `want` payload bytes, returning the remainder
 * (if any) to the free list.  b must be live, i.e. not on that list. */
static void shrink_to(Block *b, size_t want)
{
    size_t need = block_total(want);

    if (b->total >= need + MIN_BLOCK) {
        Block *rest = (Block *)((unsigned char *)b + need);
        size_t rest_total = b->total - need;

        b->total = need;

        rest->total  = rest_total;
        rest->in_use = 0;
        rest->next   = NULL;
        rest->prev   = NULL;

        /* When a live block is shrunk (realloc), the block following the
         * new remainder may already be free.  Merge it right away so two
         * adjacent free blocks are never left behind.  The remainder's
         * own left neighbour is b, which stays live. */
        {
            uintptr_t rest_end = (uintptr_t)rest + rest_total;

            if (rest_end < (uintptr_t)g_pool_end) {
                Block *m = (Block *)rest_end;

                if (block_valid(m) && !m->in_use) {
                    list_remove(m);
                    rest->total += m->total;
                }
            }
        }
        refresh_usable(rest);
        set_footer(rest);
        list_insert(rest);
    }
    refresh_usable(b);
    set_footer(b);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw, start, end;
    size_t    region;
    Block    *b;

    g_pool = g_pool_end = NULL;
    g_free = NULL;

    if (!pool || pool_bytes == 0)
        return;

    raw = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - raw)
        return; /* pool end would wrap */
    end = raw + pool_bytes;

    start = raw;
    if (start > UINTPTR_MAX - (uintptr_t)(ALIGNMENT - 1u))
        return;
    start = (uintptr_t)align_up((size_t)start, ALIGNMENT);
    if (start >= end)
        return;

    region = (size_t)(end - start) & ~(size_t)(ALIGNMENT - 1u);
    if (region < block_total(16u))
        return;

    g_pool     = (unsigned char *)start;
    g_pool_end = g_pool + region;

    b = (Block *)g_pool;
    b->total  = region;
    b->in_use = 0;
    b->next   = NULL;
    b->prev   = NULL;
    refresh_usable(b);
    set_footer(b);
    g_free = b;
}

void *allocator_malloc(size_t size)
{
    Block *b;
    size_t want, need;

    if (!size_to_block(size, &want, &need))
        return NULL;

    for (b = g_free; b != NULL; b = b->next) {
        if (b->usable < want || b->total < need)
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
    size_t want, need;

    /* Contract: power of two and a multiple of sizeof(void *). */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (!size_to_block(size, &want, &need))
        return NULL;

    for (b = g_free; b != NULL; b = b->next) {
        uintptr_t b_start, b_end, payload, aligned, nb_start;
        uintptr_t step;
        size_t front, back;

        if (b->total < need)
            continue;

        b_start = (uintptr_t)b;
        b_end   = b_start + b->total;
        payload = b_start + HDR;

        if (alignment > UINTPTR_MAX - payload)
            continue;
        aligned = (payload + (uintptr_t)alignment - 1u) &
                  ~((uintptr_t)alignment - 1u);
        front = (size_t)(aligned - payload);

        /* If the leading gap cannot be a block of its own, move up to
         * the next alignment boundary (which keeps the gap a multiple
         * of ALIGNMENT) until it can be. */
        step = (uintptr_t)(alignment < ALIGNMENT ? ALIGNMENT : alignment);
        while (front != 0 && front < MIN_BLOCK) {
            if (aligned > UINTPTR_MAX - step)
                break;
            aligned += step;
            front   += (size_t)step;
        }
        if (front != 0 && front < MIN_BLOCK)
            continue;

        /* The block we hand out starts one header before the aligned
         * payload; the leading fragment must end exactly at that header. */
        if (aligned < (uintptr_t)HDR)
            continue;
        nb_start = aligned - HDR;
        if (nb_start > b_end)
            continue;
        if ((size_t)(b_end - nb_start) < need)
            continue;

        back = (size_t)(b_end - (nb_start + need));

        list_remove(b);

        /* leading fragment becomes its own free block */
        if (front != 0) {
            Block *f = (Block *)b_start;

            f->total  = front;
            f->in_use = 0;
            f->next   = NULL;
            f->prev   = NULL;
            refresh_usable(f);
            set_footer(f);
            list_insert(f);
        }

        {
            Block *nb = (Block *)nb_start;

            nb->total  = need;
            nb->in_use = 1;
            nb->next   = NULL;
            nb->prev   = NULL;

            /* trailing remainder: split it off, or absorb it */
            if (back >= MIN_BLOCK) {
                Block *r = (Block *)(nb_start + need);

                r->total  = back;
                r->in_use = 0;
                r->next   = NULL;
                r->prev   = NULL;
                refresh_usable(r);
                set_footer(r);
                list_insert(r);
            } else {
                nb->total += back;
            }
            refresh_usable(nb);
            set_footer(nb);
            return (unsigned char *)nb + HDR;
        }
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    Block *b;
    Block *n;
    Block *p;
    uintptr_t uptr, prev_total;

    if (!ptr || !g_pool)
        return;
    uptr = (uintptr_t)ptr;
    if (uptr < (uintptr_t)g_pool + HDR || uptr >= (uintptr_t)g_pool_end)
        return;

    b = (Block *)(uptr - HDR);
    if (!block_valid(b) || !b->in_use)
        return; /* already free, or not a pointer we handed out */
    b->in_use = 0;

    /* merge with the following block when it is free */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && block_valid(n) && !n->in_use) {
        list_remove(n);
        b->total += n->total;
        set_footer(b);
    }

    /* merge with the preceding block when it is free */
    if ((uintptr_t)b > (uintptr_t)g_pool) {
        prev_total = *(size_t *)((unsigned char *)b - FTR);
        if (prev_total >= HDR + FTR &&
            prev_total <= (uintptr_t)b - (uintptr_t)g_pool) {
            p = (Block *)((uintptr_t)b - prev_total);
            if (p->total == prev_total && !p->in_use) {
                p->total += b->total;
                refresh_usable(p);
                set_footer(p);
                return; /* p is already on the free list */
            }
        }
    }

    refresh_usable(b);
    list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    Block *n;
    size_t want, need;
    size_t copy;
    void  *np;
    uintptr_t uptr;

    /* realloc(NULL, size) behaves like malloc, including size == 0. */
    if (!ptr)
        return allocator_malloc(new_size);

    if (!g_pool)
        return NULL;
    uptr = (uintptr_t)ptr;
    if (uptr < (uintptr_t)g_pool + HDR || uptr >= (uintptr_t)g_pool_end)
        return NULL;

    b = (Block *)(uptr - HDR);
    if (!block_valid(b) || !b->in_use)
        return NULL;

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!size_to_block(new_size, &want, &need))
        return NULL;

    /* Shrink in place: the first new_size bytes are already in place. */
    if (b->usable >= want) {
        shrink_to(b, want);
        return ptr;
    }

    /* Grow in place using the following block only when it is free,
     * adjacent, and the merged block is certainly large enough.  Nothing
     * is modified unless success is known, so failure is atomic. */
    n = (Block *)((unsigned char *)b + b->total);
    if ((uintptr_t)n < (uintptr_t)g_pool_end && block_valid(n) &&
        !n->in_use && b->total + n->total >= need) {
        list_remove(n);
        b->total += n->total;
        set_footer(b);
        shrink_to(b, want);
        return ptr;
    }

    /* Move: allocate a fresh block, copy, then release the old one. */
    np = allocator_malloc(new_size);
    if (!np)
        return NULL; /* original block left untouched */
    copy = b->usable < new_size ? b->usable : new_size;
    memmove(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
