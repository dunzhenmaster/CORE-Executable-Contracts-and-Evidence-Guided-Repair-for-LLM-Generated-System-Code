/*
 * Fixed-pool boundary-tag allocator (single file, no system allocator).
 *
 * Pool layout after allocator_init():
 *
 *   [prologue hdr][prologue ftr][ block ][ block ] ... [ block ][epilogue hdr]
 *    ^g_lo                       ^g_first                             ^g_hi
 *
 * Each block is [header | payload | footer]; header and footer are one
 * size_t each holding (block_bytes & ~1) | ALLOC_FLAG.  All block boundaries
 * and all block sizes are multiples of ALIGNMENT (>= sizeof(void *)), so a
 * plain allocation's payload is ALIGNMENT-aligned and every tag is naturally
 * aligned.  The epilogue ("allocated", size 0) terminates the chain; the
 * prologue's footer serves as the previous-footer of the first block.
 *
 * Invariants maintained by every operation:
 *   - blocks tile [g_first, g_hi) exactly;
 *   - no two adjacent blocks are both free (free/realloc coalesce both ways);
 *   - on any failure path nothing in the pool is modified.
 *
 * All bookkeeping lives in the pool itself plus the four fixed statics below;
 * the system allocator is never called, and there are no threads, signals,
 * atomics or filesystem access.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGNMENT   ((size_t)8)               /* >= sizeof(void *) */
#define HDR_SIZE    ((size_t)sizeof(size_t))  /* one tag word */
#define OVERHEAD    ((size_t)2 * HDR_SIZE)    /* header + footer */
#define MINBLOCK    ((size_t)2 * HDR_SIZE)    /* smallest block worth keeping */
#define ALLOC_FLAG  ((size_t)1)

static unsigned char *g_lo;    /* prologue header (aligned start of pool) */
static unsigned char *g_hi;    /* epilogue header */
static unsigned char *g_first; /* first real block */
static int g_ready;            /* 0 until a successful allocator_init() */

static size_t tag_get(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void tag_set(unsigned char *p, size_t v) {
    memcpy(p, &v, sizeof v);
}

static uintptr_t round_up(uintptr_t n, uintptr_t a) {
    return (n + a - 1) & ~(a - 1);
}

/*
 * Return the block start when ptr is the payload pointer of a live allocated
 * block; otherwise return NULL.  Never modifies the pool.
 */
static unsigned char *live_block(void *ptr) {
    unsigned char *p;
    unsigned char *b;
    size_t v, sz;

    if (!g_ready || ptr == NULL) {
        return NULL;
    }
    p = (unsigned char *)ptr;
    if (p < g_first + HDR_SIZE || p >= g_hi) {
        return NULL;
    }
    b = p - HDR_SIZE;
    v = tag_get(b);
    if (!(v & ALLOC_FLAG)) {
        return NULL;
    }
    sz = v & ~ALLOC_FLAG;
    if (sz < MINBLOCK || (sz & (ALIGNMENT - 1)) != 0) {
        return NULL;
    }
    if (b + sz > g_hi) {
        return NULL;
    }
    return b;
}

/*
 * Merge the free block [b, b+sz) with any free neighbours and write its
 * header and footer.  Neighbour tags are validated before being trusted.
 */
static void coalesce(unsigned char *b, size_t sz) {
    size_t pv = tag_get(b - HDR_SIZE);      /* footer of previous block */
    if (!(pv & ALLOC_FLAG)) {
        size_t psz = pv & ~ALLOC_FLAG;
        if (psz >= MINBLOCK && (psz & (ALIGNMENT - 1)) == 0 &&
            b - psz >= g_first) {
            b -= psz;
            sz += psz;
        }
    }
    if (b + sz < g_hi) {
        size_t nv = tag_get(b + sz);        /* header of next block */
        if (!(nv & ALLOC_FLAG)) {
            size_t nsz = nv & ~ALLOC_FLAG;
            if (nsz >= MINBLOCK && (nsz & (ALIGNMENT - 1)) == 0 &&
                b + sz + nsz <= g_hi) {
                sz += nsz;
            }
        }
    }
    tag_set(b, sz);
    tag_set(b + sz - HDR_SIZE, sz);
}

/*
 * First fit: find a free block that can hold a new block of asize bytes
 * whose payload starts at an address aligned to `align`.  On success fills
 * *b_out (block start), *bsz_out (its size) and *p_out (aligned payload).
 */
static int find_fit(size_t asize, size_t align, unsigned char **b_out,
                    size_t *bsz_out, unsigned char **p_out) {
    unsigned char *b = g_first;

    while (b < g_hi) {
        size_t v = tag_get(b);
        size_t bsz = v & ~ALLOC_FLAG;
        if (bsz < MINBLOCK) {
            break;                          /* damaged chain: give up safely */
        }
        if (!(v & ALLOC_FLAG) && bsz >= asize) {
            unsigned char *p =
                (unsigned char *)round_up((uintptr_t)b + HDR_SIZE,
                                          (uintptr_t)align);
            for (;;) {
                size_t front = (size_t)(p - HDR_SIZE - b);
                if (front != 0 && front < MINBLOCK) {
                    p += align;             /* front sliver cannot hold tags */
                    continue;
                }
                if (front <= bsz && asize <= bsz - front) {
                    *b_out = b;
                    *bsz_out = bsz;
                    *p_out = p;
                    return 1;
                }
                break;                      /* larger p only makes front bigger */
            }
        }
        b += bsz;
    }
    return 0;
}

/*
 * Carve the allocation out of the free block [b, b+bsz): optionally split
 * off the unaligned front part and the unused tail, marking both free.
 * find_fit guarantees front == 0 or front >= MINBLOCK, and front+asize<=bsz.
 */
static void *place(unsigned char *b, size_t bsz, unsigned char *p,
                   size_t asize) {
    size_t front = (size_t)(p - HDR_SIZE - b);
    size_t rem;

    if (front != 0) {
        tag_set(b, front);                  /* front stays free */
        tag_set(b + front - HDR_SIZE, front);
        b += front;
        bsz -= front;
    }
    rem = bsz - asize;
    if (rem >= MINBLOCK) {
        tag_set(b, asize | ALLOC_FLAG);
        tag_set(b + asize - HDR_SIZE, asize | ALLOC_FLAG);
        tag_set(b + asize, rem);            /* tail stays free */
        tag_set(b + asize + rem - HDR_SIZE, rem);
    } else {
        asize = bsz;                        /* absorb the small remainder */
        tag_set(b, asize | ALLOC_FLAG);
        tag_set(b + asize - HDR_SIZE, asize | ALLOC_FLAG);
    }
    return b + HDR_SIZE;
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start, end, lo, hi_raw;
    size_t avail;

    g_ready = 0;
    g_lo = g_hi = g_first = NULL;
    if (pool == NULL) {
        return;
    }

    start = (uintptr_t)pool;
    if (pool_bytes > (uintptr_t)-1 - start) {
        return;                             /* range would wrap around */
    }
    end = start + pool_bytes;
    lo = round_up(start, (uintptr_t)ALIGNMENT);
    hi_raw = end & ~((uintptr_t)ALIGNMENT - 1);
    if (lo < start || hi_raw < lo) {
        return;
    }
    if (hi_raw - lo < OVERHEAD + HDR_SIZE) {
        return;                             /* no room even for the sentinels */
    }

    g_lo = (unsigned char *)lo;
    avail = (size_t)(hi_raw - lo) - OVERHEAD - HDR_SIZE;
    if (avail < MINBLOCK) {
        g_hi = g_lo + OVERHEAD;             /* sentinel-only pool, no blocks */
    } else {
        g_hi = (unsigned char *)hi_raw - HDR_SIZE;
    }
    tag_set(g_lo, OVERHEAD | ALLOC_FLAG);            /* prologue header */
    tag_set(g_lo + HDR_SIZE, OVERHEAD | ALLOC_FLAG); /* prologue footer */
    tag_set(g_hi, ALLOC_FLAG);                       /* epilogue */
    g_first = g_lo + OVERHEAD;
    if (g_hi > g_first) {
        size_t fsz = (size_t)(g_hi - g_first);
        tag_set(g_first, fsz);                   /* one big free block */
        tag_set(g_first + fsz - HDR_SIZE, fsz);
    }
    g_ready = 1;
}

void *allocator_malloc(size_t size) {
    size_t asize, bsz;
    unsigned char *b, *p;

    if (!g_ready || size == 0) {
        return NULL;
    }
    if (size > SIZE_MAX - OVERHEAD - ALIGNMENT) {
        return NULL;                        /* request could never fit */
    }
    asize = (size_t)round_up((uintptr_t)size + OVERHEAD, (uintptr_t)ALIGNMENT);
    if (!find_fit(asize, ALIGNMENT, &b, &bsz, &p)) {
        return NULL;                        /* out of memory, nothing touched */
    }
    return place(b, bsz, p, asize);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t asize, bsz;
    unsigned char *b, *p;

    if (!g_ready || size == 0) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0) {
        return NULL;                        /* invalid alignment */
    }
    if (size > SIZE_MAX - OVERHEAD - ALIGNMENT) {
        return NULL;
    }
    asize = (size_t)round_up((uintptr_t)size + OVERHEAD, (uintptr_t)ALIGNMENT);
    if (!find_fit(asize, alignment, &b, &bsz, &p)) {
        return NULL;
    }
    return place(b, bsz, p, asize);
}

void allocator_free(void *ptr) {
    unsigned char *b = live_block(ptr);

    if (b == NULL) {
        return;                             /* NULL or unrecognized: no-op */
    }
    coalesce(b, tag_get(b) & ~ALLOC_FLAG);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    unsigned char *b;
    size_t sz, need;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    b = live_block(ptr);
    if (b == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size > SIZE_MAX - OVERHEAD - ALIGNMENT) {
        return NULL;                        /* never satisfiable, block kept */
    }
    sz = tag_get(b) & ~ALLOC_FLAG;
    need = (size_t)round_up((uintptr_t)new_size + OVERHEAD,
                            (uintptr_t)ALIGNMENT);

    if (need <= sz) {
        /* Fits in place (shrink or same size): split off a tail if worth it. */
        size_t rem = sz - need;
        if (rem >= MINBLOCK) {
            tag_set(b, need | ALLOC_FLAG);
            tag_set(b + need - HDR_SIZE, need | ALLOC_FLAG);
            coalesce(b + need, rem);
        }
        return ptr;
    }
    if (b + sz < g_hi) {
        /* Try to grow in place into a free next block. */
        size_t nv = tag_get(b + sz);
        if (!(nv & ALLOC_FLAG)) {
            size_t nsz = nv & ~ALLOC_FLAG;
            if (nsz >= MINBLOCK && sz + nsz >= need) {
                size_t total = sz + nsz;
                size_t rem = total - need;
                if (rem >= MINBLOCK) {
                    tag_set(b, need | ALLOC_FLAG);
                    tag_set(b + need - HDR_SIZE, need | ALLOC_FLAG);
                    coalesce(b + need, rem);
                } else {
                    tag_set(b, total | ALLOC_FLAG);
                    tag_set(b + total - HDR_SIZE, total | ALLOC_FLAG);
                }
                return ptr;
            }
        }
    }
    {
        /* General case: move.  On allocation failure the original block is
         * untouched and NULL is returned. */
        void *nptr = allocator_malloc(new_size);
        size_t old_usable, ncopy;
        if (nptr == NULL) {
            return NULL;
        }
        old_usable = sz - OVERHEAD;
        ncopy = old_usable < new_size ? old_usable : new_size;
        memcpy(nptr, ptr, ncopy);
        allocator_free(ptr);
        return nptr;
    }
}
