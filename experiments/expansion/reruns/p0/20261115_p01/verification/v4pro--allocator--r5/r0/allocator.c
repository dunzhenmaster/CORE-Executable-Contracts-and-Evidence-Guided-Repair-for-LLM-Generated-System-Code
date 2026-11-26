#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-block bitmap allocator over a caller-provided pool.
 *
 * The pool is carved into 16-byte blocks. A run of free blocks is found by
 * first-fit, and each allocated run is recorded (length in blocks) at its
 * head index in a fixed static table. All bookkeeping lives in fixed static
 * tables owned by this module; the pool itself is left untouched. No system
 * allocator, threads, signals, atomics, barriers, or file I/O are used.
 */

#define BLOCK       16u
#define MAX_POOL    (16u * 1024u * 1024u)            /* largest pool managed */
#define MAX_BLOCKS  (MAX_POOL / BLOCK)               /* 1 << 20 */

static unsigned char *g_base;                        /* 16-aligned pool start */
static uint32_t        g_blocks;                     /* usable blocks */

static uint64_t g_map[MAX_BLOCKS / 64];              /* used/free bitmap */
static uint32_t g_len[MAX_BLOCKS];                   /* run length at head */
static uint8_t  g_align[MAX_BLOCKS];                 /* log2 alignment at head */

static int bit_get(uint32_t i)
{
    return (int)((g_map[i >> 6] >> (i & 63u)) & 1u);
}

static void bit_set(uint32_t i, int v)
{
    uint64_t m = (uint64_t)1u << (i & 63u);
    if (v)
        g_map[i >> 6] |= m;
    else
        g_map[i >> 6] &= ~m;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p = (uintptr_t)pool;
    uintptr_t off;

    memset(g_map, 0, sizeof(g_map));
    memset(g_len, 0, sizeof(g_len));
    memset(g_align, 0, sizeof(g_align));
    g_base = NULL;
    g_blocks = 0;

    if (!pool)
        return;

    off = ((uintptr_t)0 - p) & (uintptr_t)(BLOCK - 1u);
    g_base = (unsigned char *)pool + off;
    if (pool_bytes > off)
        pool_bytes -= off;
    else
        pool_bytes = 0;
    if (pool_bytes > MAX_POOL)
        pool_bytes = MAX_POOL;
    g_blocks = (uint32_t)(pool_bytes / BLOCK);
}

/*
 * Find the first run of `need` contiguous free blocks whose start index `s`
 * makes the absolute address (g_base + s * BLOCK) a multiple of
 * (align_blocks * BLOCK). The scan walks maximal free runs, so the alignment
 * of the pool itself never turns a satisfiable request into a failure.
 */
static int32_t find_run(uint32_t need, uint32_t align_blocks)
{
    uint32_t sh = 0;
    uint32_t s;

    if (need == 0 || need > g_blocks || !g_base)
        return -1;

    if (align_blocks > 1) {
        uintptr_t step = (uintptr_t)align_blocks * BLOCK;
        uintptr_t rem  = (uintptr_t)g_base % step;   /* multiple of BLOCK */

        /* index residue whose absolute address is properly aligned */
        sh = (uint32_t)((align_blocks - ((rem / BLOCK) % align_blocks)) % align_blocks);
    }

    s = 0;
    while (s < g_blocks) {
        uint32_t e, c;

        if (bit_get(s)) {
            s++;
            continue;
        }
        e = s;
        while (e < g_blocks && !bit_get(e))
            e++;                                     /* free run is [s, e) */

        c = s;
        if (align_blocks > 1)
            c = s + (sh + align_blocks - (s % align_blocks)) % align_blocks;
        if (c <= e && need <= e - c)
            return (int32_t)c;
        s = e + 1;
    }
    return -1;
}

/*
 * Allocate `need` blocks whose start index is a multiple of 1 << align_shift
 * (so the returned address is BLOCK * (1 << align_shift) aligned).
 */
static void *alloc_run(uint32_t need, uint32_t align_shift)
{
    uint32_t align_blocks = (uint32_t)1u << align_shift;
    int32_t  s;

    if (need == 0 || need > g_blocks)
        return NULL;
    s = find_run(need, align_blocks);
    if (s < 0)
        return NULL;

    for (uint32_t i = 0; i < need; i++)
        bit_set((uint32_t)s + i, 1);
    g_len[(uint32_t)s] = need;
    g_align[(uint32_t)s] = (uint8_t)align_shift;
    return g_base + (size_t)(uint32_t)s * BLOCK;
}

void *allocator_malloc(size_t size)
{
    uint32_t need;

    if (size == 0 || size > MAX_POOL)
        return NULL;
    need = (uint32_t)((size + BLOCK - 1u) / BLOCK);
    return alloc_run(need, 0);
}

static uint32_t align_shift_of(size_t alignment)
{
    uint32_t blocks = (uint32_t)(alignment / BLOCK);
    uint32_t shift  = 0;

    while (((uint32_t)1u << shift) < blocks)
        shift++;
    return shift;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t   a;
    uint32_t need;

    if (size == 0 || size > MAX_POOL)
        return NULL;
    /* alignment must be a power of two and a multiple of the word size */
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (alignment < sizeof(void *) || alignment > MAX_POOL)
        return NULL;

    a = alignment < BLOCK ? BLOCK : alignment;
    need = (uint32_t)((size + BLOCK - 1u) / BLOCK);
    return alloc_run(need, align_shift_of(a));
}

void allocator_free(void *ptr)
{
    uintptr_t off;
    uint32_t  idx, len;

    if (!ptr)
        return;
    off = (uintptr_t)ptr - (uintptr_t)g_base;
    if (off >= (uintptr_t)g_blocks * BLOCK)
        return;
    if (off % BLOCK != 0)
        return;
    idx = (uint32_t)(off / BLOCK);
    len = g_len[idx];
    if (len == 0)
        return;
    if ((uint64_t)idx + len > (uint64_t)g_blocks)
        return;                                      /* corrupt record: ignore */
    for (uint32_t i = 0; i < len; i++)
        bit_set(idx + i, 0);
    g_len[idx] = 0;
    g_align[idx] = 0;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    uintptr_t off;
    uint32_t  idx, old, need, shift;

    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > MAX_POOL)
        return NULL; /* cannot possibly fit; keep original block */

    off = (uintptr_t)ptr - (uintptr_t)g_base;
    if (off >= (uintptr_t)g_blocks * BLOCK || off % BLOCK != 0)
        return NULL;
    idx = (uint32_t)(off / BLOCK);
    old = g_len[idx];
    if (old == 0)
        return NULL;
    need = (uint32_t)((new_size + BLOCK - 1u) / BLOCK);
    shift = g_align[idx];

    if (need <= old) {
        /* Shrink: release the tail blocks. */
        for (uint32_t i = need; i < old; i++)
            bit_set(idx + i, 0);
        g_len[idx] = need;
        return ptr;
    }

    /* Try to grow in place. */
    if ((uint64_t)idx + need <= (uint64_t)g_blocks) {
        int ok = 1;
        for (uint32_t i = old; i < need; i++) {
            if (bit_get(idx + i)) {
                ok = 0;
                break;
            }
        }
        if (ok) {
            for (uint32_t i = old; i < need; i++)
                bit_set(idx + i, 1);
            g_len[idx] = need;
            return ptr;
        }
    }

    /* Move to a fresh run, keeping the original alignment when possible. */
    {
        void  *np = alloc_run(need, shift);
        size_t copy = (size_t)old * BLOCK;

        if (!np && shift != 0)
            np = alloc_run(need, 0);
        if (np) {
            if (copy > new_size)
                copy = new_size;
            memcpy(np, ptr, copy);
            for (uint32_t i = 0; i < old; i++)
                bit_set(idx + i, 0);
            g_len[idx] = 0;
            g_align[idx] = 0;
        }
        return np;
    }
}
