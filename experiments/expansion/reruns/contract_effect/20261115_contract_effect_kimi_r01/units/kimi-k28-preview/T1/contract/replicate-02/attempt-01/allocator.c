#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * Layout: the pool is treated as a sequence of contiguous blocks.
 * Every block starts with a 16-byte header:
 *
 *   offset 0: size_t  total block size in bytes, including the header,
 *             always a multiple of 16; bit 0 is the FREE flag
 *             (1 = free, 0 = in use). Bits 1-3 are always 0.
 *   offset 8: unused padding (keeps the header at 16 bytes so that
 *             payloads stay 16-aligned when the pool base is 16-aligned).
 *
 * Blocks are address-ordered and contiguous: block at p is followed by
 * the block at p + block_size(p). g_bump marks the end of the block
 * region; space beyond it is untouched pool memory.
 *
 * Freeing marks a block free and coalesces it with its immediate
 * predecessor and successor if they are also free, so adjacent free
 * space always merges into a single larger block.
 */

#define HDR        ((size_t)16)
#define FREE_FLAG  ((size_t)1)
#define MIN_SPLIT  ((size_t)32) /* split only if remainder >= HDR + 16 */

static unsigned char *g_base; /* 16-aligned start of managed region */
static unsigned char *g_bump; /* end of the carved block region      */
static unsigned char *g_end;  /* end of the managed region           */

static size_t round_up(size_t x) { return (x + 15u) & ~(size_t)15u; }

static size_t blk_size(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof v);
    return v & ~FREE_FLAG;
}

static int blk_free(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof v);
    return (v & FREE_FLAG) != 0;
}

static void blk_put(unsigned char *p, size_t size, int is_free) {
    size_t v = size | (is_free ? FREE_FLAG : 0);
    memcpy(p, &v, sizeof v);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_base = NULL;
    g_bump = NULL;
    g_end = NULL;
    if (pool == NULL || pool_bytes < 2 * HDR + 16) {
        return;
    }
    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned = (start + 15u) & ~(uintptr_t)15u;
    size_t lead = (size_t)(aligned - start);
    if (pool_bytes <= lead + 32) {
        return;
    }
    g_base = (unsigned char *)aligned;
    g_end = (unsigned char *)pool + round_up(pool_bytes - lead) + lead;
    if (g_end > (unsigned char *)pool + pool_bytes) {
        g_end = (unsigned char *)aligned + ((pool_bytes - lead) & ~(size_t)15u);
    }
    g_bump = g_base;
}

/* First-fit search over the implicit list, then bump-carve. */
static void *alloc_internal(size_t payload) {
    if (g_base == NULL) {
        return NULL;
    }
    if (payload > (size_t)-1 - HDR) {
        return NULL;
    }
    size_t need = round_up(payload + HDR);
    if (need < payload) { /* overflow */
        return NULL;
    }

    unsigned char *p = g_base;
    while (p < g_bump) {
        size_t sz = blk_size(p);
        if (blk_free(p) && sz >= need) {
            if (sz - need >= MIN_SPLIT) {
                blk_put(p, need, 0);
                blk_put(p + need, sz - need, 1);
            } else {
                blk_put(p, sz, 0);
            }
            return p + HDR;
        }
        p += sz;
    }

    if ((size_t)(g_end - g_bump) >= need) {
        unsigned char *b = g_bump;
        blk_put(b, need, 0);
        g_bump = b + need;
        return b + HDR;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    if (size == 0) {
        return NULL;
    }
    return alloc_internal(size);
}

static int valid_alignment(size_t alignment) {
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0) {
        return 0; /* not a power of two, or smaller than sizeof(void*) */
    }
    if (alignment & (sizeof(void *) - 1)) {
        return 0; /* not a multiple of sizeof(void*) */
    }
    return 1;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || !valid_alignment(alignment)) {
        return NULL;
    }
    /* Reserve slack of `alignment` bytes plus one header so that the
     * aligned sub-block can always be carved out of what we get. */
    if (size > (size_t)-1 - alignment - HDR) {
        return NULL;
    }
    size_t reserve = round_up(size) + alignment;
    unsigned char *big = (unsigned char *)alloc_internal(reserve);
    if (big == NULL) {
        return NULL;
    }

    unsigned char *bstart = big - HDR;
    size_t bsz = blk_size(bstart);
    uintptr_t q = ((uintptr_t)big + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
    size_t gap = (size_t)(q - (uintptr_t)big);

    size_t want = round_up(size);
    size_t need = HDR + want;

    if (gap == 0) {
        /* Already aligned: split the tail off as a free block. */
        if (bsz - need >= MIN_SPLIT) {
            blk_put(bstart, need, 0);
            blk_put(bstart + need, bsz - need, 1);
        } /* else: keep the whole block, slight overallocation */
        return big;
    }

    /* gap is a nonzero multiple of 16 (>= 16), so a header fits. */
    blk_put(bstart, gap, 1); /* leading gap becomes a free block */

    unsigned char *nstart = (unsigned char *)(q - HDR);
    size_t tail = bsz - gap - need;
    if (tail >= MIN_SPLIT) {
        blk_put(nstart, need, 0);
        blk_put(nstart + need, tail, 1);
    } else {
        blk_put(nstart, bsz - gap, 0); /* absorb the slop */
    }
    return (void *)(q);
}

void allocator_free(void *ptr) {
    if (ptr == NULL || g_base == NULL) {
        return;
    }
    unsigned char *p = (unsigned char *)ptr - HDR;
    size_t sz = blk_size(p);
    blk_put(p, sz, 1);

    /* Coalesce with successor. */
    unsigned char *next = p + sz;
    if (next < g_bump && blk_free(next)) {
        size_t nsz = blk_size(next);
        blk_put(p, sz + nsz, 1);
        sz += nsz;
    }

    /* Coalesce with predecessor, found by walking from the base. */
    unsigned char *w = g_base;
    while (w < p) {
        size_t wsz = blk_size(w);
        if (w + wsz == p) {
            if (blk_free(w)) {
                blk_put(w, wsz + sz, 1);
            }
            break;
        }
        if (wsz == 0) { /* should never happen; defensive */
            break;
        }
        w += wsz;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    unsigned char *p = (unsigned char *)ptr - HDR;
    size_t bsz = blk_size(p);
    size_t old_payload = bsz - HDR;
    size_t want = round_up(new_size);
    size_t need = HDR + want;

    if (need <= bsz) {
        /* Shrink (or same size): split off the surplus if worthwhile. */
        if (bsz - need >= MIN_SPLIT) {
            blk_put(p, need, 0);
            blk_put(p + need, bsz - need, 1);
        }
        return ptr;
    }

    /* Try to grow in place by absorbing a free successor. */
    unsigned char *next = p + bsz;
    if (next < g_bump && blk_free(next)) {
        size_t nsz = blk_size(next);
        if (bsz + nsz >= need) {
            size_t total = bsz + nsz;
            if (total - need >= MIN_SPLIT) {
                blk_put(p, need, 0);
                blk_put(p + need, total - need, 1);
            } else {
                blk_put(p, total, 0);
            }
            return ptr;
        }
    }

    /* Move: allocate, copy min(old, new) bytes, free the old block. */
    void *np = allocator_malloc(new_size);
    if (np == NULL) {
        return NULL; /* original block left unchanged */
    }
    memcpy(np, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return np;
}
