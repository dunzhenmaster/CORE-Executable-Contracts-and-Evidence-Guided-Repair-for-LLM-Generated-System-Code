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
    uintptr_t off = ((uintptr_t)0 - p) & (uintptr_t)(BLOCK - 1u);

    g_base = (unsigned char *)pool + off;
    if (pool_bytes > off)
        pool_bytes -= off;
    else
        pool_bytes = 0;
    if (pool_bytes > MAX_POOL)
        pool_bytes = MAX_POOL;
    g_blocks = (uint32_t)(pool_bytes / BLOCK);

    memset(g_map, 0, sizeof(g_map));
    memset(g_len, 0, sizeof(g_len));
}

/* First-fit scan for a run of `need` contiguous free blocks. */
static int32_t find_run(uint32_t need)
{
    uint32_t s = 0;

    if (need == 0 || need > g_blocks)
        return -1;
    while (s + need <= g_blocks) {
        uint32_t len = 0;
        if (bit_get(s)) {
            s++;
            continue;
        }
        while (s + len < g_blocks && len < need && !bit_get(s + len))
            len++;
        if (len == need)
            return (int32_t)s;
        s += len + 1; /* skip past the busy block that ended the run */
    }
    return -1;
}

/*
 * Allocate `need` blocks whose start index is a multiple of `align_blocks`
 * (so the returned address is 16 * align_blocks aligned).
 */
static void *alloc_run(uint32_t need, uint32_t align_blocks)
{
    int32_t  s;
    uint32_t start;

    if (need == 0)
        return NULL;
    if (align_blocks < 1)
        align_blocks = 1;

    if (align_blocks > 1) {
        s = find_run(need + align_blocks - 1u);
        if (s < 0)
            return NULL;
        start = ((uint32_t)s + align_blocks - 1u) / align_blocks * align_blocks;
    } else {
        s = find_run(need);
        if (s < 0)
            return NULL;
        start = (uint32_t)s;
    }

    for (uint32_t i = 0; i < need; i++)
        bit_set(start + i, 1);
    g_len[start] = need;
    return g_base + start * BLOCK;
}

void *allocator_malloc(size_t size)
{
    uint32_t need;

    if (size == 0 || size > MAX_POOL)
        return NULL;
    need = (uint32_t)((size + BLOCK - 1u) / BLOCK);
    return alloc_run(need, 1);
}

static uint32_t next_pow2(uint32_t v)
{
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    uint32_t a, align_blocks, need;

    if (size == 0)
        return NULL;
    if (alignment < BLOCK)
        alignment = BLOCK;
    if (alignment > MAX_POOL)
        return NULL;
    a = next_pow2((uint32_t)alignment);
    align_blocks = a / BLOCK;
    need = (uint32_t)((size + BLOCK - 1u) / BLOCK);
    return alloc_run(need, align_blocks);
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
    for (uint32_t i = 0; i < len; i++)
        bit_set(idx + i, 0);
    g_len[idx] = 0;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    uintptr_t off;
    uint32_t  idx, old, need;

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

    if (need <= old) {
        /* Shrink: release the tail blocks. */
        for (uint32_t i = need; i < old; i++)
            bit_set(idx + i, 0);
        g_len[idx] = need;
        return ptr;
    }

    /* Try to grow in place. */
    if (idx + need <= g_blocks) {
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

    /* Move to a fresh run. */
    {
        void  *np = alloc_run(need, 1);
        size_t copy = (size_t)old * BLOCK;

        if (np) {
            if (copy > new_size)
                copy = new_size;
            memcpy(np, ptr, copy);
            for (uint32_t i = 0; i < old; i++)
                bit_set(idx + i, 0);
            g_len[idx] = 0;
        }
        return np;
    }
}
