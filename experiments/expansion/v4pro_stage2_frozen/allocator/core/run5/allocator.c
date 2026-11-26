#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator. All bookkeeping lives inside the caller-provided
 * pool; no system allocator is used.
 *
 * Block layout (block starts and sizes are multiples of 16):
 *   [0 .. 8)         word: total block size | flags (bit 0 = free)
 *   [8 .. 16)        spare word
 *   payload begins at offset payload_off (>= 16). The word at
 *   payload_off - 8 stores payload_off itself (back-pointer), so
 *   free(ptr) can recover the block start for aligned blocks.
 *   [end-8 .. end)   word: total block size | flags (footer)
 */

#define HDR_SIZE ((size_t)16)
#define FTR_SIZE ((size_t)8)
#define MIN_BLOCK ((size_t)32)
#define SIZE_MASK (~(size_t)15)
#define FREE_FLAG ((size_t)1)

static unsigned char *g_pool;
static size_t g_heap_start; /* offset of the first block */
static size_t g_heap_end;   /* offset one past the last block */

static size_t hdr_get(size_t o) { return *(size_t *)(g_pool + o); }
static size_t ftr_get(size_t o) { return *(size_t *)(g_pool + o - FTR_SIZE); }
static void hdr_set(size_t o, size_t w) { *(size_t *)(g_pool + o) = w; }
static void ftr_set(size_t o, size_t w) { *(size_t *)(g_pool + o - FTR_SIZE) = w; }
static size_t wsize(size_t w) { return w & SIZE_MASK; }
static int wfree(size_t w) { return (int)(w & FREE_FLAG); }
static size_t align16(size_t x) { return (x + 15u) & SIZE_MASK; }

/*
 * Allocate `size` bytes with the payload placed at offset `payload_off`
 * from the block start. First fit with splitting.
 */
static void *alloc_block(size_t size, size_t payload_off) {
    size_t o, w, bs, needed, rest;
    if (g_pool == NULL) return NULL;
    if (payload_off < HDR_SIZE || payload_off > SIZE_MAX - FTR_SIZE)
        return NULL;
    if (size > SIZE_MAX - payload_off - FTR_SIZE - 15u) return NULL;
    needed = align16(payload_off + size + FTR_SIZE);
    if (needed < MIN_BLOCK) needed = MIN_BLOCK;
    o = g_heap_start;
    while (o < g_heap_end) {
        w = hdr_get(o);
        bs = wsize(w);
        if (wfree(w) && bs >= needed) {
            rest = bs - needed;
            if (rest >= MIN_BLOCK) {
                hdr_set(o + needed, rest | FREE_FLAG);
                ftr_set(o + needed + rest, rest | FREE_FLAG);
            } else {
                needed = bs;
            }
            hdr_set(o, needed);
            ftr_set(o + needed, needed);
            *(size_t *)(g_pool + o + payload_off - FTR_SIZE) = payload_off;
            return g_pool + o + payload_off;
        }
        o += bs;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t p0, ustart, uend;
    size_t sz;
    g_pool = (unsigned char *)pool;
    if (pool == NULL) {
        g_heap_start = 0;
        g_heap_end = 0;
        return;
    }
    p0 = (uintptr_t)pool;
    ustart = (p0 + 15u) & ~(uintptr_t)15u;
    uend = (pool_bytes > (size_t)(UINTPTR_MAX - p0)) ? UINTPTR_MAX
                                                     : p0 + pool_bytes;
    uend &= ~(uintptr_t)15u;
    if (uend < ustart || uend - ustart < MIN_BLOCK) {
        g_heap_start = 0;
        g_heap_end = 0;
        return;
    }
    g_heap_start = (size_t)(ustart - p0);
    g_heap_end = (size_t)(uend - p0);
    sz = (size_t)(uend - ustart);
    hdr_set(g_heap_start, sz | FREE_FLAG);
    ftr_set(g_heap_end, sz | FREE_FLAG);
    *(size_t *)(g_pool + g_heap_start + FTR_SIZE) = 0;
}

void *allocator_malloc(size_t size) {
    if (size == 0) return NULL;
    return alloc_block(size, HDR_SIZE);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    unsigned char *raw;
    uintptr_t a;
    size_t payload_off;
    if (size == 0) return NULL;
    if (alignment < sizeof(void *)) return NULL;
    if ((alignment & (alignment - 1u)) != 0u) return NULL;
    if ((alignment % sizeof(void *)) != 0u) return NULL;
    if (size > SIZE_MAX - alignment) return NULL;
    /*
     * Allocate a raw block with `alignment` bytes of slack so the payload
     * can be aligned regardless of the pool's own alignment.
     */
    raw = alloc_block(size + alignment, HDR_SIZE);
    if (raw == NULL) return NULL;
    if ((uintptr_t)raw > UINTPTR_MAX - (alignment - 1u)) {
        allocator_free(raw);
        return NULL;
    }
    a = ((uintptr_t)raw + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    payload_off = (size_t)(a - (uintptr_t)(raw - HDR_SIZE));
    *(size_t *)((unsigned char *)a - FTR_SIZE) = payload_off;
    return (void *)a;
}

void allocator_free(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;
    size_t o, payload_off, sz, w;
    if (p == NULL || g_pool == NULL) return;
    if (p < g_pool || (size_t)(p - g_pool) < HDR_SIZE) return;
    if ((size_t)(p - g_pool) >= g_heap_end) return;
    payload_off = *(size_t *)(p - FTR_SIZE);
    if (payload_off < HDR_SIZE) return;
    o = (size_t)(p - g_pool) - payload_off;
    if (o < g_heap_start || o >= g_heap_end) return;
    w = hdr_get(o);
    if (wfree(w)) return; /* already free: ignore */
    sz = wsize(w);
    /* Coalesce with the previous block via its footer. */
    if (o > g_heap_start) {
        size_t pw = ftr_get(o);
        if (wfree(pw)) {
            size_t ps = wsize(pw);
            o -= ps;
            sz += ps;
        }
    }
    /* Coalesce with the next block via its header. */
    {
        size_t n = o + sz;
        if (n < g_heap_end) {
            size_t nw = hdr_get(n);
            if (wfree(nw)) sz += wsize(nw);
        }
    }
    hdr_set(o, sz | FREE_FLAG);
    ftr_set(o + sz, sz | FREE_FLAG);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    unsigned char *p = (unsigned char *)ptr;
    size_t o, w, payload_off, cur, usable, needed, n, merged, rest;
    if (p == NULL) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(p);
        return NULL;
    }
    if (g_pool == NULL) return NULL;
    if (p < g_pool || (size_t)(p - g_pool) < HDR_SIZE) return NULL;
    if ((size_t)(p - g_pool) >= g_heap_end) return NULL;
    payload_off = *(size_t *)(p - FTR_SIZE);
    if (payload_off < HDR_SIZE) return NULL;
    o = (size_t)(p - g_pool) - payload_off;
    if (o < g_heap_start || o >= g_heap_end) return NULL;
    w = hdr_get(o);
    if (wfree(w)) return NULL; /* not a live block */
    cur = wsize(w);
    usable = cur - payload_off - FTR_SIZE;
    /* Shrink (or same size): keep the block as is; bytes are preserved. */
    if (new_size <= usable) return p;
    if (new_size > SIZE_MAX - payload_off - FTR_SIZE - 15u) return NULL;
    needed = align16(payload_off + new_size + FTR_SIZE);
    if (needed < MIN_BLOCK) needed = MIN_BLOCK;
    /* Try to extend in place when the next block is free. */
    n = o + cur;
    if (n < g_heap_end && wfree(hdr_get(n)) && cur + wsize(hdr_get(n)) >= needed) {
        merged = cur + wsize(hdr_get(n));
        rest = merged - needed;
        if (rest >= MIN_BLOCK) {
            hdr_set(o + needed, rest | FREE_FLAG);
            ftr_set(o + needed + rest, rest | FREE_FLAG);
        } else {
            needed = merged;
        }
        hdr_set(o, needed);
        ftr_set(o + needed, needed);
        *(size_t *)(g_pool + o + payload_off - FTR_SIZE) = payload_off;
        return p;
    }
    /* Otherwise allocate a fresh block; on failure leave original intact. */
    {
        /* Recover the payload's alignment (largest power of two dividing
         * payload_off) so an aligned block stays aligned when moved. */
        size_t al = payload_off & ((size_t)0 - payload_off);
        void *nb = allocator_aligned_alloc(al, new_size);
        if (nb == NULL) return NULL;
        memcpy(nb, p, usable < new_size ? usable : new_size);
        allocator_free(p);
        return nb;
    }
}
