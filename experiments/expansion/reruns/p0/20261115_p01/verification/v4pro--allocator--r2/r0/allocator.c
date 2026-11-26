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
 * Invariants kept by this file:
 *   - blocks tile the pool exactly, without gaps;
 *   - every free block is linked into g_free exactly once;
 *   - usable == total - HDR - FTR for every block, in use or free;
 *   - the eight bytes in front of a block (unless it is the first) are
 *     the footer of the block that precedes it.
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

#define HDR       (sizeof(Block))
#define FTR       (sizeof(size_t))
#define ALIGNMENT 16u
#define SPLIT_MIN 80u   /* smallest split worth making */
#define MIN_BLOCK (HDR + FTR)

/* payloads must be ALIGNMENT-aligned whenever block starts are */
_Static_assert(sizeof(Block) % ALIGNMENT == 0,
               "Block header must be a multiple of ALIGNMENT");
_Static_assert(MIN_BLOCK <= SPLIT_MIN,
               "split threshold must leave a representable block");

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

static size_t pool_bytes(void)
{
    return g_pool ? (size_t)(g_pool_end - g_pool) : 0u;
}

/* True when b looks like a block header that lives inside the pool.
 * Used to reject bogus pointers handed to free()/realloc(). */
static int block_ok(const Block *b)
{
    uintptr_t p    = (uintptr_t)b;
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t end  = (uintptr_t)g_pool_end;

    if (!g_pool || p < base || p >= end)
        return 0;
    if (end - p < HDR)              /* header would not fit */
        return 0;
    if ((p - base) % ALIGNMENT != 0)
        return 0;
    if (b->total < MIN_BLOCK || b->total % ALIGNMENT != 0)
        return 0;
    if (end - p < b->total)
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

/* Absorb every free block that directly follows b into b.  b keeps its
 * own start and is left out of the free list; callers insert it (or not)
 * afterwards.  Keeps the heap free of two adjacent free blocks. */
static void merge_next_free(Block *b)
{
    for (;;) {
        Block *n = (Block *)((unsigned char *)b + b->total);

        if ((unsigned char *)n >= g_pool_end || !block_ok(n) || n->in_use)
            break;
        list_remove(n);
        b->total += n->total;
        b->usable = b->total - HDR - FTR;
        set_footer(b);
    }
}

/* Carve block b down to `size` usable bytes, returning the remainder
 * (if any) to the free list.  Caller must have removed b from the
 * list if b was free.  Updates b->usable to its real capacity. */
static void carve_block(Block *b, size_t size)
{
    size_t need = block_total(size);

    if (b->total >= need + SPLIT_MIN) {
        Block *rest = (Block *)((unsigned char *)b + need);
        rest->total  = b->total - need;
        rest->usable = rest->total - HDR - FTR;
        rest->in_use = 0;
        set_footer(rest);
        b->total = need;
        merge_next_free(rest);
        list_insert(rest);
    }
    b->usable = b->total - HDR - FTR;
    set_footer(b);
}

void allocator_init(void *pool, size_t bytes)
{
    uintptr_t start = align_up((size_t)(uintptr_t)pool, ALIGNMENT);
    uintptr_t end   = (uintptr_t)pool + bytes;
    size_t    region;

    if (!pool || start >= end) {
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
    size_t need;

    if (!g_pool || size > pool_bytes())
        return NULL;                 /* cannot ever fit; also no overflow */

    need = block_total(size);

    for (b = g_free; b; b = b->next) {
        if (b->total < need)
            continue;
        list_remove(b);
        carve_block(b, size);
        b->in_use = 1;
        return (unsigned char *)b + HDR;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    Block *b;
    size_t need;

    if (!g_pool)
        return NULL;
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u)
        return NULL;                 /* not a power of two */
    if (alignment < ALIGNMENT)
        alignment = ALIGNMENT;       /* 16-aligned memory serves them all */
    if (size > pool_bytes())
        return NULL;

    need = block_total(size);

    for (b = g_free; b; b = b->next) {
        uintptr_t b_addr   = (uintptr_t)b;
        uintptr_t payload  = b_addr + HDR;
        uintptr_t aligned  = (payload + (uintptr_t)alignment - 1u) &
                             ~((uintptr_t)alignment - 1u);
        size_t    front;
        size_t    b_total = b->total;

        if (aligned < payload)
            continue;                /* address wraparound */
        front = (size_t)(aligned - payload);
        if (front != 0 && front < SPLIT_MIN) {
            /* The gap in front of the payload must be a real block, so
             * push the payload to the next alignment slot that leaves
             * enough room for one. */
            size_t bump  = SPLIT_MIN - front;
            size_t steps = (bump + alignment - 1u) / alignment;
            if (steps > (SIZE_MAX - front) / alignment)
                continue;
            front += steps * alignment;
        }

        if (front > b_total)
            continue;                /* aligned slot lies past this block */
        if (b_total - front < need)
            continue;                /* block too small after alignment */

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

        Block *nb = (Block *)((unsigned char *)b + front);
        nb->total  = need;
        nb->usable = need - HDR - FTR;
        nb->in_use = 1;
        set_footer(nb);

        /* trailing remainder: split it off, or absorb it */
        {
            size_t back = b_total - front - need;
            if (back >= SPLIT_MIN) {
                Block *r = (Block *)((unsigned char *)nb + need);
                r->total  = back;
                r->usable = back - HDR - FTR;
                r->in_use = 0;
                set_footer(r);
                merge_next_free(r);
                list_insert(r);
            } else if (back != 0) {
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
    if (uptr % ALIGNMENT != 0)
        return;

    b = (Block *)(uptr - HDR);
    if (!block_ok(b) || !b->in_use)
        return; /* already free or not a block header */
    b->in_use = 0;
    b->usable = b->total - HDR - FTR;

    /* merge with every following block that is free */
    merge_next_free(b);

    /* merge with the preceding block(s) when they are free */
    while ((unsigned char *)b > g_pool) {
        size_t prev_total = *(size_t *)((unsigned char *)b - FTR);
        Block *p;

        if (prev_total < MIN_BLOCK || prev_total % ALIGNMENT != 0 ||
            (size_t)((unsigned char *)b - g_pool) < prev_total)
            break;
        p = (Block *)((unsigned char *)b - prev_total);
        if (!block_ok(p) || p->in_use)
            break;
        list_remove(p);
        p->total += b->total;
        p->usable = p->total - HDR - FTR;
        set_footer(p);
        b = p;
    }

    list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    Block *n;
    size_t need;
    void  *np;
    size_t copy;

    if (!ptr)
        return allocator_malloc(new_size);
    if (!g_pool)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if ((uintptr_t)ptr < (uintptr_t)g_pool + HDR ||
        (uintptr_t)ptr >= (uintptr_t)g_pool_end ||
        (uintptr_t)ptr % ALIGNMENT != 0)
        return NULL;

    b = (Block *)((unsigned char *)ptr - HDR);
    if (!block_ok(b) || !b->in_use)
        return NULL;
    if (new_size > pool_bytes())
        return NULL;

    need = block_total(new_size);

    /* shrink in place */
    if (b->total >= need) {
        carve_block(b, new_size);
        return ptr;
    }

    /* grow in place using free blocks that follow, stopping once it fits */
    n = (Block *)((unsigned char *)b + b->total);
    if ((unsigned char *)n < g_pool_end && block_ok(n) && !n->in_use) {
        while (b->total < need) {
            n = (Block *)((unsigned char *)b + b->total);
            if ((unsigned char *)n >= g_pool_end || !block_ok(n) ||
                n->in_use)
                break;
            list_remove(n);
            b->total += n->total;
            b->usable = b->total - HDR - FTR;
            set_footer(b);
        }
        if (b->total >= need) {
            carve_block(b, new_size);
            return ptr;
        }
    }

    /* allocate elsewhere and copy; on failure the original block is
     * left untouched */
    np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    copy = b->usable < new_size ? b->usable : new_size;
    memmove(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
