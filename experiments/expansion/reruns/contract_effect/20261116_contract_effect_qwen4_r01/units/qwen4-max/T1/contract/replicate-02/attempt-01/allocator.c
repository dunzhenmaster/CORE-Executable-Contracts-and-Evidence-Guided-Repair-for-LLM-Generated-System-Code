#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define PTR_ALIGN sizeof(void *)
#define HDR_SIZE (2 * sizeof(size_t))
#define FOOT_SIZE sizeof(size_t)
#define OVERHEAD (HDR_SIZE + FOOT_SIZE)
#define MIN_BLOCK (OVERHEAD + PTR_ALIGN)
#define USED_FLAG ((size_t)1)

/*
 * Block layout (all sizes multiples of PTR_ALIGN):
 *   [size|used flag][prev block total size][payload ...][footer: total size]
 * The footer is always present, so the previous block is always locatable.
 * A permanently-used sentinel block at the pool end stops forward merges.
 */

static unsigned char *g_first;
static unsigned char *g_end;

static size_t rd(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void wr(unsigned char *p, size_t v) {
    memcpy(p, &v, sizeof v);
}

static size_t blk_size(const unsigned char *h) {
    return rd(h) & ~USED_FLAG;
}

static int blk_used(const unsigned char *h) {
    return (rd(h) & USED_FLAG) != 0;
}

static void set_hdr(unsigned char *h, size_t total, int used, size_t prev) {
    wr(h, total | (used ? USED_FLAG : 0));
    wr(h + sizeof(size_t), prev);
    wr(h + total - FOOT_SIZE, total);
}

static size_t round_up_ptr(size_t n) {
    return (n + (PTR_ALIGN - 1)) & ~(size_t)(PTR_ALIGN - 1);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_first = NULL;
    g_end = NULL;
    if (!pool || pool_bytes == 0) return;

    uintptr_t s = (uintptr_t)pool;
    uintptr_t e = s + pool_bytes;
    s = (s + (PTR_ALIGN - 1)) & ~(uintptr_t)(PTR_ALIGN - 1);
    e &= ~(uintptr_t)(PTR_ALIGN - 1);
    if (e <= s || (size_t)(e - s) < MIN_BLOCK + OVERHEAD) return;

    g_first = (unsigned char *)s;
    g_end = (unsigned char *)e;

    size_t total = (size_t)(e - s);
    size_t free_size = total - OVERHEAD; /* sentinel: header + footer, used */
    set_hdr(g_first, free_size, 0, 0);
    set_hdr(g_end - OVERHEAD, OVERHEAD, 1, free_size);
}

static void *alloc_internal(size_t alignment, size_t size) {
    if (!g_first || size == 0) return NULL;
    if (size > SIZE_MAX - OVERHEAD - PTR_ALIGN) return NULL;
    size_t need = HDR_SIZE + round_up_ptr(size) + FOOT_SIZE;

    for (unsigned char *h = g_first; h < g_end; h += blk_size(h)) {
        if (blk_used(h)) continue;
        size_t bsz = blk_size(h);

        uintptr_t payload = (uintptr_t)h + HDR_SIZE;
        size_t mis = (size_t)(payload % alignment);
        size_t pad = mis ? alignment - mis : 0;
        /* Front fragment must be 0 or a valid free block. */
        while (pad != 0 && pad < MIN_BLOCK) pad += alignment;
        if (pad > bsz || bsz - pad < need) continue;

        unsigned char *q = h + pad;
        size_t prev = rd(h + sizeof(size_t));
        if (pad) {
            set_hdr(h, pad, 0, prev);
            prev = pad;
        }

        size_t rem = bsz - pad - need;
        if (rem >= MIN_BLOCK) {
            set_hdr(q, need, 1, prev);
            set_hdr(q + need, rem, 0, need);
            wr(q + need + rem + sizeof(size_t), rem);
        } else {
            size_t whole = need + rem;
            set_hdr(q, whole, 1, prev);
            wr(q + whole + sizeof(size_t), whole);
        }
        return q + HDR_SIZE;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_internal(PTR_ALIGN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 ||
        alignment % PTR_ALIGN != 0)
        return NULL;
    return alloc_internal(alignment, size);
}

void allocator_free(void *ptr) {
    if (!ptr || !g_first) return;
    unsigned char *h = (unsigned char *)ptr - HDR_SIZE;
    if (!blk_used(h)) return;

    size_t sz = blk_size(h);
    size_t prev = rd(h + sizeof(size_t));

    unsigned char *next = h + sz;
    if (next < g_end && !blk_used(next)) sz += blk_size(next);

    if (prev) {
        unsigned char *p = h - prev;
        if (!blk_used(p)) {
            h = p;
            sz += prev;
            prev = rd(p + sizeof(size_t));
        }
    }

    set_hdr(h, sz, 0, prev);
    wr(h + sz + sizeof(size_t), sz);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_first) return NULL;

    unsigned char *h = (unsigned char *)ptr - HDR_SIZE;
    size_t old_total = blk_size(h);
    size_t old_payload = old_total - OVERHEAD;
    size_t prev = rd(h + sizeof(size_t));

    if (new_size > SIZE_MAX - OVERHEAD - PTR_ALIGN) return NULL;
    size_t need = HDR_SIZE + round_up_ptr(new_size) + FOOT_SIZE;

    if (need <= old_total) {
        size_t rem = old_total - need;
        if (rem >= MIN_BLOCK) {
            set_hdr(h, need, 1, prev);
            set_hdr(h + need, rem, 0, need);
            wr(h + need + rem + sizeof(size_t), rem);
        }
        return ptr;
    }

    unsigned char *next = h + old_total;
    if (next < g_end && !blk_used(next) &&
        blk_size(next) >= need - old_total) {
        size_t combined = old_total + blk_size(next);
        size_t rem = combined - need;
        if (rem >= MIN_BLOCK) {
            set_hdr(h, need, 1, prev);
            set_hdr(h + need, rem, 0, need);
            wr(h + need + rem + sizeof(size_t), rem);
        } else {
            set_hdr(h, combined, 1, prev);
            wr(h + combined + sizeof(size_t), combined);
        }
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return np;
}