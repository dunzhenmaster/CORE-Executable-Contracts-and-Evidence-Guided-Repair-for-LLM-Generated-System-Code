#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool boundary-tag allocator. All bookkeeping lives inside the
 * caller-provided pool; the only allocator-owned state is two statics
 * (g_base, g_size). No system allocator is used.
 *
 * Block layout (all addresses are multiples of 8):
 *
 *   B          block start
 *   |<- gap ->|<- 16-byte header ->|<- usable bytes ->|<- 8-byte footer ->|
 *
 *   - For an allocation whose user pointer needs an alignment gap g > 0,
 *     a one-word GAP marker (g | FLAG_GAP) is written at B so the linear
 *     walk can skip to the real header.
 *   - The real header lives at h0 = B + g and holds two words:
 *       word0: total block size (multiple of 8, includes header+footer)
 *              OR'ed with FLAG_FREE when the block is free
 *       word1: the gap g (bytes between B and h0)
 *   - The user pointer is h0 + 16, so it is always 8-byte aligned and,
 *     for aligned allocations, aligned to the requested alignment.
 *   - A one-word footer with the same meta word lives at h0 + total - 8.
 *
 * Free blocks are always normalized to gap == 0 on free(), so every
 * block start is a valid header for the linear walk and boundary tags
 * allow O(1) coalescing with both neighbours.
 */

#define HDR_SZ    (2u * sizeof(uintptr_t))  /* 16 */
#define FTR_SZ    sizeof(uintptr_t)         /* 8  */
#define FLAG_FREE 1u
#define FLAG_GAP  2u
#define FLAGS     3u
#define MIN_FREE  (HDR_SZ + FTR_SZ + 8u)    /* smallest free block */

static unsigned char *g_base;
static size_t g_size;

static uintptr_t read_word(const unsigned char *p)
{
    uintptr_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void write_word(unsigned char *p, uintptr_t v)
{
    memcpy(p, &v, sizeof v);
}

/* Write the two header words and the footer of the block starting at b,
 * whose header sits at b + gap and whose total size is total. */
static void put_block(unsigned char *b, size_t gap, size_t total, int is_free)
{
    uintptr_t meta = (uintptr_t)total | (is_free ? FLAG_FREE : 0u);
    write_word(b + gap, meta);
    write_word(b + gap + sizeof(uintptr_t), (uintptr_t)gap);
    write_word(b + gap + total - FTR_SZ, meta);
}

static size_t round8(size_t n)
{
    return (n + 7u) & ~(size_t)7u;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p = (uintptr_t)pool;
    uintptr_t aligned;
    size_t off, avail;

    if (pool == 0) {
        g_base = 0;
        g_size = 0;
        return;
    }
    aligned = (p + 7u) & ~(uintptr_t)7u;
    if (aligned < p) {           /* paranoid overflow guard */
        g_base = 0;
        g_size = 0;
        return;
    }
    off = (size_t)(aligned - p);
    if (off > pool_bytes) {
        g_base = 0;
        g_size = 0;
        return;
    }
    avail = (pool_bytes - off) & ~(size_t)7u;
    if (avail < MIN_FREE) {
        g_base = 0;
        g_size = 0;
        return;
    }
    g_base = (unsigned char *)aligned;
    g_size = avail;
    put_block(g_base, 0, avail, 1);
}

/* First-fit walk over the pool. `need` is the usable size (already
 * rounded to a multiple of 8 and >= 8); `align` is 8 for plain malloc
 * or the requested alignment. Returns the usable pointer or NULL. */
static void *alloc_block(size_t need, size_t align)
{
    unsigned char *cur = g_base;
    unsigned char *end = g_base + g_size;

    while (cur < end) {
        uintptr_t meta = read_word(cur);
        size_t t = (size_t)(meta & ~(uintptr_t)FLAGS);

        if (meta & FLAG_GAP) {          /* skip gap marker */
            cur += t;
            continue;
        }
        if (meta & FLAG_FREE) {
            size_t g = (size_t)((align - (((uintptr_t)cur + HDR_SZ) % align)) % align);
            if (t >= g + HDR_SZ + need + FTR_SZ) {
                size_t remain = t - g - (HDR_SZ + need + FTR_SZ);
                size_t alloc_total = HDR_SZ + need + FTR_SZ;

                if (remain < MIN_FREE) {    /* absorb sliver into the allocation */
                    alloc_total = t - g;
                    remain = 0;
                }
                if (g > 0) {
                    write_word(cur, (uintptr_t)g | FLAG_GAP);
                }
                put_block(cur, g, alloc_total, 0);
                if (remain > 0) {
                    unsigned char *nb = cur + g + alloc_total;
                    put_block(nb, 0, remain, 1);
                }
                return cur + g + HDR_SZ;
            }
        }
        cur += t;
    }
    return 0;
}

void *allocator_malloc(size_t size)
{
    if (size == 0 || g_size == 0) return 0;
    if (size > g_size - MIN_FREE) return 0;
    return alloc_block(round8(size), 8u);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || size == 0) return 0;
    if ((alignment & (alignment - 1u)) != 0u) return 0;   /* power of two */
    if (alignment % sizeof(void *) != 0u) return 0;       /* multiple of 8 */
    if (g_size == 0) return 0;
    if (size > g_size - MIN_FREE) return 0;
    return alloc_block(round8(size), alignment);
}

void allocator_free(void *ptr)
{
    unsigned char *end;
    unsigned char *h0;
    unsigned char *b;
    uintptr_t meta;
    size_t total, gap;

    if (ptr == 0 || g_size == 0) return;
    end = g_base + g_size;

    h0 = (unsigned char *)ptr - HDR_SZ;
    if (h0 < g_base || h0 >= end) return;      /* not one of our pointers */
    meta = read_word(h0);
    if (meta & FLAG_FREE) return;              /* already free (defensive) */
    total = (size_t)(meta & ~(uintptr_t)FLAGS);
    gap = (size_t)read_word(h0 + sizeof(uintptr_t));
    b = h0 - gap;
    if (b < g_base || gap + total > (size_t)(end - b)) return;
    total += gap;                              /* full span including gap */

    /* Coalesce with the previous block via its boundary-tag footer. */
    if (b > g_base) {
        uintptr_t pf = read_word(b - FTR_SZ);
        if ((pf & FLAGS) == FLAG_FREE) {
            size_t pt = (size_t)(pf & ~(uintptr_t)FLAGS);
            b -= pt;
            total += pt;
        }
    }
    /* Coalesce with the next block via its header. The freed span is
     * [b, b + total), so the neighbour starts at b + total. */
    if (b + total < end) {
        uintptr_t nm = read_word(b + total);
        if ((nm & FLAGS) == FLAG_FREE) {
            total += (size_t)(nm & ~(uintptr_t)FLAGS);
        }
    }

    put_block(b, 0, total, 1);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *end;
    unsigned char *h0;
    unsigned char *b;
    uintptr_t meta;
    size_t total, gap, usable, need;

    if (ptr == 0) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return 0;
    }
    if (g_size == 0) return 0;
    if (new_size > g_size - MIN_FREE) return 0;
    need = round8(new_size);

    end = g_base + g_size;
    h0 = (unsigned char *)ptr - HDR_SZ;
    if (h0 < g_base || h0 >= end) return 0;
    meta = read_word(h0);
    if (meta & FLAG_FREE) return 0;
    total = (size_t)(meta & ~(uintptr_t)FLAGS);
    gap = (size_t)read_word(h0 + sizeof(uintptr_t));
    b = h0 - gap;
    if (b < g_base || b + gap + total > end) return 0;
    usable = total - HDR_SZ - FTR_SZ;

    if (need <= usable) {
        return ptr;                /* already fits; content stays in place */
    }

    /* Try growing in place by absorbing the next block if it is free.
     * Nothing is modified unless the grow can actually succeed. */
    if (b + gap + total < end) {
        uintptr_t nm = read_word(b + gap + total);
        if ((nm & FLAGS) == FLAG_FREE) {
            size_t nt = (size_t)(nm & ~(uintptr_t)FLAGS);
            if (total + nt >= HDR_SZ + need + FTR_SZ) {
                size_t merged = total + nt;
                size_t alloc_total = HDR_SZ + need + FTR_SZ;
                size_t remain = merged - alloc_total;

                if (remain < MIN_FREE) {
                    alloc_total = merged;
                    remain = 0;
                }
                put_block(b, gap, alloc_total, 0);
                if (remain > 0) {
                    unsigned char *nb = b + gap + alloc_total;
                    put_block(nb, 0, remain, 1);
                }
                return ptr;
            }
        }
    }

    /* Otherwise allocate a fresh block, copy the preserved bytes and
     * free the original. On allocation failure nothing has changed. */
    {
        void *np = allocator_malloc(new_size);
        if (np == 0) return 0;
        if (usable < new_size) {
            memcpy(np, ptr, usable);
        } else {
            memcpy(np, ptr, new_size);
        }
        allocator_free(ptr);
        return np;
    }
}
