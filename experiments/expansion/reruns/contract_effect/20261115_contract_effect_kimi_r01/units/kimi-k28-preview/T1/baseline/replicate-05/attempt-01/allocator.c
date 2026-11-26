#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Simple first-fit allocator over a caller-provided pool.
 *
 * All bookkeeping lives in a fixed static table of chunk descriptors.
 * Returned pointers are offsets into the (aligned) pool base.
 */

#define MAX_CHUNKS 1024

typedef struct {
    size_t offset; /* offset from aligned pool base */
    size_t size;   /* bytes, multiple of 16 */
    int    used;
} chunk_t;

static unsigned char *g_pool;      /* original pool as given */
static unsigned char *g_base;      /* 16-aligned base inside the pool */
static size_t         g_total;     /* usable bytes from g_base */
static chunk_t        g_chunks[MAX_CHUNKS];
static int            g_nchunks;

static size_t align_up(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    size_t skip;

    g_pool    = (unsigned char *)pool;
    g_nchunks = 0;

    if (pool == 0 || pool_bytes == 0) {
        g_base  = 0;
        g_total = 0;
        return;
    }

    /* Align the base to 16 bytes; consume the slack from the front. */
    skip  = (size_t)((16u - ((uintptr_t)pool & 15u)) & 15u);
    g_base  = g_pool + skip;
    g_total = (pool_bytes > skip) ? (pool_bytes - skip) : 0;
    g_total &= ~(size_t)15u;
}

/* Insert chunk keeping the table sorted by offset. Returns index or -1. */
static int chunk_insert(size_t offset, size_t size, int used)
{
    int i, pos;

    if (g_nchunks >= MAX_CHUNKS)
        return -1;

    pos = g_nchunks;
    for (i = 0; i < g_nchunks; i++) {
        if (g_chunks[i].offset > offset) {
            pos = i;
            break;
        }
    }
    for (i = g_nchunks; i > pos; i--)
        g_chunks[i] = g_chunks[i - 1];
    g_chunks[pos].offset = offset;
    g_chunks[pos].size   = size;
    g_chunks[pos].used   = used;
    g_nchunks++;
    return pos;
}

static void chunk_remove(int idx)
{
    int i;
    for (i = idx; i < g_nchunks - 1; i++)
        g_chunks[i] = g_chunks[i + 1];
    g_nchunks--;
}

/* Coalesce with free neighbors of g_chunks[idx]. */
static void chunk_coalesce(int idx)
{
    if (idx < 0 || idx >= g_nchunks || g_chunks[idx].used)
        return;
    while (idx + 1 < g_nchunks &&
           !g_chunks[idx + 1].used &&
           g_chunks[idx].offset + g_chunks[idx].size == g_chunks[idx + 1].offset) {
        g_chunks[idx].size += g_chunks[idx + 1].size;
        chunk_remove(idx + 1);
    }
    while (idx > 0 &&
           !g_chunks[idx - 1].used &&
           g_chunks[idx - 1].offset + g_chunks[idx - 1].size == g_chunks[idx].offset) {
        g_chunks[idx - 1].size += g_chunks[idx].size;
        chunk_remove(idx);
        idx--;
    }
}

/*
 * Find a gap big enough for (size) bytes at (align) alignment and
 * allocate it. Returns pointer or NULL.
 */
static void *alloc_aligned(size_t align, size_t size)
{
    size_t prev_end, pos, need;
    int i, idx;

    if (g_base == 0 || size == 0)
        return 0;

    need = align_up(size, 16);

    /* Try the gap before the first chunk. */
    prev_end = 0;
    for (i = 0; i <= g_nchunks; i++) {
        size_t gap_end = (i < g_nchunks) ? g_chunks[i].offset : g_total;
        pos = align_up(prev_end, align);
        if (pos + need <= gap_end) {
            idx = chunk_insert(pos, need, 1);
            if (idx < 0)
                return 0;
            return g_base + pos;
        }
        if (i < g_nchunks)
            prev_end = g_chunks[i].offset + g_chunks[i].size;
    }
    return 0;
}

void *allocator_malloc(size_t size)
{
    return alloc_aligned(16, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment < sizeof(void *))
        return 0;
    if ((alignment & (alignment - 1)) != 0)
        return 0; /* must be a power of two */
    return alloc_aligned(alignment, size);
}

void allocator_free(void *ptr)
{
    size_t off, i;

    if (ptr == 0 || g_base == 0)
        return;
    off = (size_t)((unsigned char *)ptr - g_base);
    for (i = 0; i < (size_t)g_nchunks; i++) {
        if (g_chunks[i].offset == off) {
            g_chunks[i].used = 0;
            chunk_coalesce(i);
            return;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t off, copy, i;
    void *np;

    if (ptr == 0)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return 0;
    }

    off = (size_t)((unsigned char *)ptr - g_base);
    for (i = 0; i < (size_t)g_nchunks; i++) {
        if (g_chunks[i].offset == off) {
            np = allocator_malloc(new_size);
            if (np == 0)
                return 0;
            copy = g_chunks[i].size < new_size ? g_chunks[i].size : new_size;
            memcpy(np, ptr, copy);
            allocator_free(ptr);
            return np;
        }
    }
    return 0; /* foreign pointer */
}
