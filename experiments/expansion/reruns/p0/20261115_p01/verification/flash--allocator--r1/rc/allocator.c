/*
 * A small, self-contained allocator over a caller-provided fixed pool.
 *
 * Layout: the pool is a sequence of contiguous "blocks".  Each block starts
 * with a 16-byte header containing its total size (header included) and the
 * total size of the physically preceding block (0 for the first block).
 * The low bit of `size` is the "free" flag; all sizes are multiples of 16 so
 * the flag never collides with the size.
 *
 * Free blocks are kept in a doubly linked free list whose links live in the
 * block payload (free payloads are always at least sizeof(flink_t) bytes).
 * The free list head is a fixed static; all other bookkeeping lives in the
 * pool itself.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define HDR   ((size_t)16) /* block header size, keeps payload 16-aligned */
#define ALIGN ((size_t)16) /* minimum block/payload alignment */

typedef struct blk {
    size_t size;      /* total size incl. header, multiple of 16; bit0 = free */
    size_t prev_size; /* total size of previous physical block; 0 if first */
} blk_t;

typedef struct flink {
    blk_t *next;
    blk_t *prev;
} flink_t;

#define MIN_BLOCK \
    ((((HDR) + sizeof(flink_t)) + ((ALIGN) - 1)) & ~((ALIGN) - 1))

_Static_assert(sizeof(blk_t) <= HDR, "block header does not fit in HDR");
_Static_assert(MIN_BLOCK >= HDR + sizeof(flink_t),
               "minimum block cannot hold free-list links");

static char   *g_start;      /* first block of the arena */
static char   *g_end;        /* one past the last usable byte */
static size_t  g_bytes;      /* total usable bytes (many of 16) */
static blk_t  *g_free;       /* free-list head */
static int     g_ready;      /* set once initialized */

/* ------------------------------------------------------------------ */
/* block helpers                                                       */
/* ------------------------------------------------------------------ */

static size_t blk_size(const blk_t *b)
{
    return b->size & ~(size_t)1;
}

static int blk_is_free(const blk_t *b)
{
    return (int)(b->size & (size_t)1);
}

static void blk_set(blk_t *b, size_t size, int is_free)
{
    b->size = (size & ~(size_t)1) | (is_free ? (size_t)1 : (size_t)0);
}

/* Update prev_size of the block that physically follows `addr`+`size`,
 * if such a block exists. */
static void fix_next_prev(char *addr, size_t size)
{
    char *n = addr + size;
    if (n < g_end)
        ((blk_t *)n)->prev_size = size;
}

static flink_t *links(blk_t *b)
{
    return (flink_t *)(void *)((char *)b + HDR);
}

/* ------------------------------------------------------------------ */
/* free list                                                           */
/* ------------------------------------------------------------------ */

static void fl_push(blk_t *b)
{
    flink_t *l = links(b);

    l->prev = NULL;
    l->next = g_free;
    if (g_free)
        links(g_free)->prev = b;
    g_free = b;
    blk_set(b, blk_size(b), 1);
}

static void fl_remove(blk_t *b)
{
    flink_t *l = links(b);

    if (l->prev)
        links(l->prev)->next = l->next;
    else
        g_free = l->next;
    if (l->next)
        links(l->next)->prev = l->prev;
    l->next = NULL;
    l->prev = NULL;
}

/* ------------------------------------------------------------------ */
/* coalescing / release                                                */
/* ------------------------------------------------------------------ */

static blk_t *merge_next(blk_t *b)
{
    char   *na = (char *)b + blk_size(b);
    blk_t  *n;
    size_t  total;

    if (na >= g_end)
        return b;
    n = (blk_t *)(void *)na;
    if (!blk_is_free(n))
        return b;

    fl_remove(n);
    total = blk_size(b) + blk_size(n);
    blk_set(b, total, 1);
    fix_next_prev((char *)b, total);
    return b;
}

static blk_t *merge_prev(blk_t *b)
{
    blk_t *p;
    size_t total;

    if (b->prev_size == 0)
        return b;
    if ((size_t)((char *)b - g_start) < b->prev_size)
        return b; /* corrupt prev_size: leave block alone */
    p = (blk_t *)(void *)((char *)b - b->prev_size);
    if (!blk_is_free(p))
        return b;

    fl_remove(p);
    total = blk_size(p) + blk_size(b);
    blk_set(p, total, 1);
    fix_next_prev((char *)p, total);
    return p;
}

/* Mark `b` free, coalesce it with free neighbours, and put it on the list.
 * `b` must not already be on the free list. */
static void release_block(blk_t *b)
{
    blk_set(b, blk_size(b), 1);
    b = merge_next(b);
    b = merge_prev(b);
    fl_push(b);
}

/* ------------------------------------------------------------------ */
/* carving                                                             */
/* ------------------------------------------------------------------ */

/* Take `payload` bytes of usable space out of free block `b`, leaving
 * `head_pad` bytes at the front as a free block (0, or >= MIN_BLOCK), and
 * splitting off a free tail when it is large enough.  Returns the payload
 * pointer.  `b` must be on the free list. */
static void *carve(blk_t *b, size_t head_pad, size_t payload)
{
    size_t total = blk_size(b);
    size_t prev_sz = b->prev_size;
    size_t used = HDR + payload;

    fl_remove(b);

    if (head_pad != 0) {
        blk_t *front = b;
        blk_t *n;
        char  *na;

        blk_set(front, head_pad, 1);
        front->prev_size = prev_sz;
        fl_push(front);

        na = (char *)b + head_pad;
        n = (blk_t *)(void *)na;
        n->prev_size = head_pad;
        blk_set(n, total - head_pad, 0);
        b = n;
        total -= head_pad;
    }

    if (total - used >= MIN_BLOCK) {
        size_t tail = total - used;
        blk_t *t = (blk_t *)(void *)((char *)b + used);

        blk_set(b, used, 0);
        t->prev_size = used;
        blk_set(t, tail, 1);
        fix_next_prev((char *)t, tail);
        fl_push(t);
    } else {
        /* absorb the remainder into this block */
        blk_set(b, total, 0);
        fix_next_prev((char *)b, total);
    }

    return (char *)b + HDR;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw = (uintptr_t)pool;
    uintptr_t base = (raw + (ALIGN - 1)) & ~((uintptr_t)ALIGN - 1);
    size_t    skip = (size_t)(base - raw);
    size_t    usable;
    blk_t    *b;

    g_start = NULL;
    g_end = NULL;
    g_bytes = 0;
    g_free = NULL;
    g_ready = 1;

    if (pool == NULL || pool_bytes <= skip)
        return;

    usable = (pool_bytes - skip) & ~(ALIGN - 1);
    if (usable < MIN_BLOCK)
        return;

    g_start = (char *)base;
    g_end = g_start + usable;
    g_bytes = usable;

    b = (blk_t *)(void *)g_start;
    b->prev_size = 0;
    blk_set(b, usable, 1);
    fl_push(b);
}

void *allocator_malloc(size_t size)
{
    size_t payload;
    size_t need;
    blk_t *b;

    if (!g_ready)
        return NULL;
    if (size == 0) /* a zero-byte request is not satisfiable */
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    if (size > g_bytes)
        return NULL;

    payload = (size + (ALIGN - 1)) & ~(ALIGN - 1);
    if (payload < size) /* overflow */
        return NULL;
    need = HDR + payload;
    if (need < HDR)
        return NULL;

    for (b = g_free; b != NULL; b = links(b)->next) {
        if (blk_size(b) >= need)
            return carve(b, 0, payload);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t payload;
    blk_t *b;

    if (!g_ready)
        return NULL;
    if (alignment == 0)
        return NULL;
    if ((alignment & (alignment - 1)) != 0)
        return NULL; /* not a power of two */
    if (alignment % sizeof(void *) != 0)
        return NULL; /* not a multiple of sizeof(void*) */
    if (size == 0) /* a zero-byte request is not satisfiable */
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    if (size > g_bytes)
        return NULL;

    payload = (size + (ALIGN - 1)) & ~(ALIGN - 1);

    for (b = g_free; b != NULL; b = links(b)->next) {
        char     *p = (char *)b + HDR;
        uintptr_t addr = (uintptr_t)p;
        uintptr_t want;
        size_t    pad;

        if (addr > (uintptr_t)-1 - (uintptr_t)(alignment - 1))
            continue;
        want = (addr + (uintptr_t)(alignment - 1)) &
               ~((uintptr_t)alignment - 1);
        pad = (size_t)(want - addr);

        /* A non-zero front pad must itself be a valid free block. */
        while (pad != 0 && pad < MIN_BLOCK)
            pad += alignment;

        if (pad > blk_size(b))
            continue;
        if (blk_size(b) - pad < HDR + payload)
            continue;

        return carve(b, pad, payload);
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    blk_t *b;

    if (!g_ready || ptr == NULL)
        return;

    b = (blk_t *)(void *)((char *)ptr - HDR);
    if (b < (blk_t *)(void *)g_start || (char *)b >= g_end)
        return; /* not from this allocator */
    if (blk_is_free(b))
        return; /* double free: ignore */

    release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    blk_t *b;
    size_t payload;
    size_t cur;
    size_t need;

    if (!g_ready)
        return NULL;
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    if (new_size > g_bytes) /* cannot fit in the pool at all */
        return NULL;

    b = (blk_t *)(void *)((char *)ptr - HDR);
    payload = (new_size + (ALIGN - 1)) & ~(ALIGN - 1);
    if (payload < new_size) /* overflow */
        return NULL;
    cur = blk_size(b);
    need = HDR + payload;
    if (need < HDR) /* overflow */
        return NULL;

    /* Shrink in place. */
    if (cur >= need) {
        if (cur - need >= MIN_BLOCK) {
            size_t tail = cur - need;
            blk_t *t = (blk_t *)(void *)((char *)b + need);

            blk_set(b, need, 0);
            t->prev_size = need;
            blk_set(t, tail, 1);
            fix_next_prev((char *)t, tail);
            release_block(t);
        }
        return ptr;
    }

    /* Grow in place by absorbing the following free block. */
    {
        char *na = (char *)b + cur;

        if (na < g_end) {
            blk_t *n = (blk_t *)(void *)na;

            if (blk_is_free(n)) {
                size_t comb = cur + blk_size(n);

                if (comb >= need) {
                    fl_remove(n);
                    if (comb - need >= MIN_BLOCK) {
                        size_t tail = comb - need;
                        blk_t *t = (blk_t *)(void *)((char *)b + need);

                        blk_set(b, need, 0);
                        t->prev_size = need;
                        blk_set(t, tail, 1);
                        fix_next_prev((char *)t, tail);
                        fl_push(t);
                    } else {
                        blk_set(b, comb, 0);
                        fix_next_prev((char *)b, comb);
                    }
                    return ptr;
                }
            }
        }
    }

    /* Fall back to allocate + copy + free. */
    {
        void  *np = allocator_malloc(new_size);
        size_t old_payload = cur - HDR;
        size_t n = old_payload < new_size ? old_payload : new_size;

        if (np == NULL)
            return NULL;
        if (n)
            memcpy(np, ptr, n);
        allocator_free(ptr);
        return np;
    }
}
