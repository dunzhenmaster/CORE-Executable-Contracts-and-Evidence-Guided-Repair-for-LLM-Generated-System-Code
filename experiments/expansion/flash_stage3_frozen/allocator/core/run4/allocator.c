/*
 * allocator.c - fixed-pool allocator.
 *
 * All bookkeeping lives in a fixed-size static block table; the system
 * allocator is never used.  Blocks are stored as an address-ordered array,
 * so neighbouring blocks are adjacent entries.
 *
 * Freed blocks are marked free in O(1).  Contiguous free blocks are merged
 * when a request needs their combined space (and a full compaction sweep is
 * run when a request fails), which keeps large requests satisfiable without
 * paying O(n) per free().
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_MIN  ((size_t)sizeof(void *))
#define MAX_BLOCKS 262144u
#define NONE       ((size_t)-1)

typedef struct {
    size_t start; /* byte offset from g_base */
    size_t size;  /* usable bytes */
    int    used;
} Block;

static Block          g_blocks[MAX_BLOCKS];
static size_t         g_count;        /* live table entries */
static size_t         g_free_entries; /* number of free entries */
static size_t         g_hint;         /* next-fit rover (entry index) */
static unsigned char *g_base;         /* aligned pool start */
static size_t         g_capacity;
static int            g_ready;
static int            g_dirty;        /* free entries may have become adjacent */

/* ---------------------------------------------------------------- helpers */

/* Round the absolute address (g_base + off) up to `a` (a power of two),
 * returning the resulting offset from g_base, or NONE on overflow. */
static size_t align_offset(size_t off, size_t a)
{
    uintptr_t addr = (uintptr_t)g_base + off;

    if (a - 1u > UINTPTR_MAX - addr)
        return NONE;
    return (size_t)(((addr + (a - 1u)) & ~(uintptr_t)(a - 1u)) -
                    (uintptr_t)g_base);
}

static void insert_block(size_t idx, size_t start, size_t size, int used)
{
    if (idx > g_count || g_count >= MAX_BLOCKS)
        return;
    memmove(&g_blocks[idx + 1], &g_blocks[idx],
            (g_count - idx) * sizeof(Block));
    g_blocks[idx].start = start;
    g_blocks[idx].size  = size;
    g_blocks[idx].used  = used;
    g_count++;
    if (!used) {
        g_free_entries++;
        g_dirty = 1;
    }
}

static void remove_block(size_t idx)
{
    if (idx >= g_count)
        return;
    if (!g_blocks[idx].used)
        g_free_entries--;
    memmove(&g_blocks[idx], &g_blocks[idx + 1],
            (g_count - idx - 1) * sizeof(Block));
    g_count--;
}

/* Merge the contiguous free entries i..j into entry i. */
static void merge_run(size_t i, size_t j)
{
    if (j <= i || j >= g_count)
        return;
    g_blocks[i].size = (g_blocks[j].start + g_blocks[j].size) -
                       g_blocks[i].start;
    g_free_entries -= (j - i);
    memmove(&g_blocks[i + 1], &g_blocks[j + 1],
            (g_count - j - 1) * sizeof(Block));
    g_count -= (j - i);
}

/* Merge every pair of contiguous free entries in one linear pass. */
static void compact_runs(void)
{
    size_t out = 0;

    for (size_t i = 0; i < g_count; i++) {
        if (out > 0) {
            Block *last = &g_blocks[out - 1];
            Block *cur  = &g_blocks[i];

            if (!last->used && !cur->used &&
                last->start + last->size == cur->start) {
                last->size += cur->size;
                continue;
            }
        }
        g_blocks[out] = g_blocks[i];
        out++;
    }
    g_count = out;

    g_free_entries = 0;
    for (size_t i = 0; i < g_count; i++)
        if (!g_blocks[i].used)
            g_free_entries++;
    g_dirty = 0;
    if (g_hint >= g_count)
        g_hint = 0;
}

/* Locate the live block that starts exactly at ptr. */
static size_t find_block(const void *ptr)
{
    uintptr_t addr = (uintptr_t)ptr;
    size_t lo, hi, off;

    if (!g_ready || !ptr)
        return NONE;
    if (addr < (uintptr_t)g_base || addr >= (uintptr_t)g_base + g_capacity)
        return NONE;

    off = (size_t)(addr - (uintptr_t)g_base);
    lo = 0;
    hi = g_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (g_blocks[mid].start < off)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < g_count && g_blocks[lo].start == off && g_blocks[lo].used)
        return lo;
    return NONE;
}

/* Can a block of `size` bytes with the given alignment start inside the
 * contiguous free extent [g_blocks[i].start, run_end)? */
static int run_fits(size_t i, size_t run_end, size_t alignment, size_t size,
                    size_t *start_out)
{
    size_t start = align_offset(g_blocks[i].start, alignment);

    if (start == NONE || start > run_end)
        return 0;
    if (size > run_end - start)
        return 0;
    *start_out = start;
    return 1;
}

/* Carve an allocation of `size` bytes at `start` out of free entry i
 * (a single block whose extent contains [start, start + size)). */
static void *take_from(size_t i, size_t start, size_t size)
{
    Block *b     = &g_blocks[i];
    size_t bstart = b->start;
    size_t bend   = bstart + b->size;
    size_t end    = start + size;
    size_t lead   = start - bstart;
    size_t tail   = bend - end;
    size_t extra  = (lead > 0 ? 1u : 0u) + (tail > 0 ? 1u : 0u);
    size_t uidx;

    if (g_count + extra > MAX_BLOCKS) {
        /* No room to split: only the untrimmed block can be handed out. */
        if (lead != 0)
            return NULL;
        b->used = 1;
        g_free_entries--;
        g_hint = i + 1;
        return g_base + bstart;
    }

    b->start = start;
    b->size  = size;
    b->used  = 1;
    g_free_entries--;
    uidx = i;

    if (lead > 0) {
        insert_block(i, bstart, lead, 0);
        uidx = i + 1;
    }
    if (tail > 0)
        insert_block(uidx + 1, end, tail, 0);

    g_hint = uidx + 1;
    return g_base + start;
}

/* First-fit (with a next-fit hint) over free extents. */
static void *try_alloc(size_t alignment, size_t size)
{
    size_t i, j, end, start;

    /* Fast path: retry near the last successful allocation. */
    if (g_hint < g_count && !g_blocks[g_hint].used) {
        i   = g_hint;
        end = g_blocks[i].start + g_blocks[i].size;
        j   = i;
        while (j + 1 < g_count && !g_blocks[j + 1].used &&
               g_blocks[j + 1].start == end) {
            end += g_blocks[j + 1].size;
            j++;
        }
        if (run_fits(i, end, alignment, size, &start)) {
            merge_run(i, j);
            void *p = take_from(i, start, size);
            if (p)
                return p;
        }
    }

    /* Full address-ordered scan. */
    i = 0;
    while (i < g_count) {
        if (g_blocks[i].used) {
            i++;
            continue;
        }
        end = g_blocks[i].start + g_blocks[i].size;
        j   = i;
        while (j + 1 < g_count && !g_blocks[j + 1].used &&
               g_blocks[j + 1].start == end) {
            end += g_blocks[j + 1].size;
            j++;
        }

        if (run_fits(i, end, alignment, size, &start)) {
            merge_run(i, j);
            void *p = take_from(i, start, size);
            if (p)
                return p;
            i = i + 1; /* entries after i shifted; block i is now used */
            continue;
        }
        i = j + 1;
    }
    return NULL;
}

static void *alloc_impl(size_t alignment, size_t size)
{
    void *p;

    if (!g_ready || size == 0 || g_count == 0)
        return NULL;

    p = try_alloc(alignment, size);
    if (p)
        return p;

    /* Merging may unlock space that was split across several free entries. */
    if (g_dirty && g_free_entries > 1) {
        compact_runs();
        p = try_alloc(alignment, size);
    }
    return p;
}

/* ------------------------------------------------------------- public API */

void allocator_init(void *pool, size_t pool_bytes)
{
    g_count        = 0;
    g_free_entries = 0;
    g_hint         = 0;
    g_base         = NULL;
    g_capacity     = 0;
    g_ready        = 0;
    g_dirty        = 0;

    if (!pool || pool_bytes == 0)
        return;

    {
        uintptr_t p = (uintptr_t)pool;
        uintptr_t a = (p + (ALIGN_MIN - 1u)) & ~(uintptr_t)(ALIGN_MIN - 1u);
        size_t skip = (size_t)(a - p);

        if (skip >= pool_bytes)
            return;

        g_base     = (unsigned char *)a;
        g_capacity = pool_bytes - skip;
    }

    g_blocks[0].start = 0;
    g_blocks[0].size  = g_capacity;
    g_blocks[0].used  = 0;
    g_count           = 1;
    g_free_entries    = 1;
    g_ready           = 1;
}

void *allocator_malloc(size_t size)
{
    return alloc_impl(ALIGN_MIN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || size == 0)
        return NULL;
    if ((alignment & (alignment - 1u)) != 0) /* not a power of two */
        return NULL;
    if (alignment % sizeof(void *) != 0)    /* not a multiple of pointer */
        return NULL;
    return alloc_impl(alignment, size);
}

void allocator_free(void *ptr)
{
    size_t idx = find_block(ptr);

    if (idx == NONE)
        return;

    g_blocks[idx].used = 0;
    g_free_entries++;
    g_dirty = 1;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t idx;
    Block *b;
    size_t old;

    if (!ptr)
        return allocator_malloc(new_size); /* NULL when new_size == 0 */
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_ready)
        return NULL;

    idx = find_block(ptr);
    if (idx == NONE)
        return NULL;

    b   = &g_blocks[idx];
    old = b->size;

    if (new_size <= old) {
        if (new_size < old) {
            size_t tail_start = b->start + new_size;
            size_t tail_size  = old - new_size;

            b->size = new_size;
            insert_block(idx + 1, tail_start, tail_size, 0);
        }
        return ptr;
    }

    /* Grow in place when the following free extent is large enough. */
    if (idx + 1 < g_count && !g_blocks[idx + 1].used) {
        size_t j = idx + 1;
        size_t run_end = g_blocks[j].start + g_blocks[j].size;

        if (g_blocks[j].start == b->start + old) {
            while (j + 1 < g_count && !g_blocks[j + 1].used &&
                   g_blocks[j + 1].start == run_end) {
                run_end += g_blocks[j + 1].size;
                j++;
            }
            if (run_end - b->start >= new_size) {
                size_t end, rem;

                merge_run(idx + 1, j);
                b = &g_blocks[idx];
                b->size = new_size;
                end = b->start + new_size;
                rem = run_end - end;
                if (rem > 0) {
                    g_blocks[idx + 1].start = end;
                    g_blocks[idx + 1].size  = rem;
                } else {
                    remove_block(idx + 1);
                }
                return ptr;
            }
        }
    }

    /* Move to a fresh block; the original is untouched on failure. */
    {
        void *np = alloc_impl(ALIGN_MIN, new_size);

        if (!np)
            return NULL;
        memcpy(np, ptr, old);
        allocator_free(ptr);
        return np;
    }
}
