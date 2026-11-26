/*
 * allocator.c -- fixed-pool allocator.
 *
 * All bookkeeping lives inside the caller-provided pool (boundary-tag blocks).
 * No system allocator, no threads, no signals/atomics, no file system.
 *
 * Block layout:
 *   struct Blk { size_t size; size_t prev_size; };  -- header, 16 bytes
 *   size      : total block size incl. header; low bit = "free" flag
 *   prev_size : total size of the preceding block in the pool; 0 = none
 *
 * Invariants maintained:
 *   - every block size is a multiple of GRAN (16)
 *   - every block size >= MIN_BLOCK
 *   - no two adjacent blocks are both free (merged eagerly on free)
 *   - prev_size of a block equals the total size of its predecessor
 *   - payload of a block is (unsigned char *)block + HDR_SIZE
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define GRAN      ((size_t)16)
#define HDR_SIZE  (2 * sizeof(size_t))
#define MIN_BLOCK ((size_t)32)

typedef struct Blk {
    size_t size;
    size_t prev_size;
} Blk;

static unsigned char *g_base;
static unsigned char *g_end;
static int g_valid;

/* ---- header helpers ---------------------------------------------------- */

static size_t blk_total(const Blk *b) { return b->size & ~(size_t)7; }
static int blk_is_free(const Blk *b) { return (int)(b->size & (size_t)1); }

static void blk_mark(Blk *b, size_t total, int is_free)
{
    b->size = total | (is_free ? (size_t)1 : (size_t)0);
}

static int round_up_gran(size_t v, size_t *out)
{
    if (v == 0)
        return 0;
    if (v > SIZE_MAX - (GRAN - 1))
        return 0;
    *out = (v + (GRAN - 1)) & ~(GRAN - 1);
    return 1;
}

/* ---- carving ---------------------------------------------------------- */

/* p: start of a free block of `total` bytes; q: aligned payload address
 * inside [p + HDR_SIZE, p + total); need: usable bytes required. */
static void *carve(unsigned char *p, size_t total, unsigned char *q,
                   size_t need)
{
    size_t gap = (size_t)(q - HDR_SIZE - p);
    size_t used = gap + HDR_SIZE + need; /* bytes consumed from p */
    size_t rem = total - used;
    int absorb = (rem < MIN_BLOCK);
    /* The allocated block starts at `a` (p + gap), so its total size is
     * measured from `a`, not from `p`: the gap belongs to the lead block. */
    size_t alloc_total = HDR_SIZE + need + (absorb ? rem : 0);
    size_t old_prev = ((Blk *)p)->prev_size;
    Blk *a;

    if (gap > 0) {
        Blk *lead = (Blk *)p;
        blk_mark(lead, gap, 1);
        lead->prev_size = old_prev;
        a = (Blk *)(p + gap);
        a->prev_size = gap;
    } else {
        a = (Blk *)p;
        a->prev_size = old_prev;
    }
    blk_mark(a, alloc_total, 0);

    {
        if (!absorb) {
            Blk *f = (Blk *)(p + used);          /* start of trailing free block */
            unsigned char *succ = (unsigned char *)f + rem; /* f's successor */

            blk_mark(f, rem, 1);
            f->prev_size = alloc_total;
            if (succ < g_end)
                ((Blk *)succ)->prev_size = rem;
        } else {
            unsigned char *after = (unsigned char *)a + alloc_total;

            if (after < g_end)
                ((Blk *)after)->prev_size = alloc_total;
        }
    }
    return (void *)((unsigned char *)a + HDR_SIZE);
}

/* ---- core allocation -------------------------------------------------- */

static void *alloc_core(size_t alignment, size_t size)
{
    size_t need;
    unsigned char *p;

    if (!g_valid || size == 0)
        return NULL;
    if (alignment < sizeof(void *))
        return NULL;
    if ((alignment & (alignment - 1)) != 0) /* not a power of two */
        return NULL;
    if (alignment % sizeof(void *) != 0)    /* not a multiple of ptr size */
        return NULL;
    if (!round_up_gran(size, &need))
        return NULL;
    if (need > SIZE_MAX - HDR_SIZE) /* header + payload cannot be represented */
        return NULL;

    p = g_base;
    while (p < g_end) {
        Blk *b = (Blk *)p;
        size_t total = blk_total(b);

        if (total < MIN_BLOCK || total > (size_t)(g_end - p))
            return NULL; /* corrupt block chain: fail safe */

        if (blk_is_free(b)) {
            uintptr_t minq = (uintptr_t)(p + HDR_SIZE);
            uintptr_t amask = (uintptr_t)alignment - 1;

            if (amask <= UINTPTR_MAX - minq) {
                uintptr_t q = (minq + amask) & ~amask;
                size_t gap = (size_t)(q - minq);
                int ok = 1;

                /* A leading fragment smaller than MIN_BLOCK cannot exist as
                 * its own block, so push the payload to the next aligned
                 * address until the fragment is either gone or big enough. */
                while (gap != 0 && gap < MIN_BLOCK) {
                    if (q > UINTPTR_MAX - alignment) {
                        ok = 0;
                        break;
                    }
                    q += alignment;
                    gap += alignment;
                }

                if (ok && (gap == 0 || gap >= MIN_BLOCK) && gap <= total &&
                    HDR_SIZE <= total - gap &&
                    need <= total - gap - HDR_SIZE) {
                    return carve(p, total, (unsigned char *)q, need);
                }
            }
        }
        p += total;
    }
    return NULL;
}

/* ---- releasing -------------------------------------------------------- */

static void release_block(Blk *a)
{
    size_t sz = blk_total(a);
    unsigned char *np;

    blk_mark(a, sz, 1);

    np = (unsigned char *)a + sz;
    if (np < g_end) {
        Blk *nb = (Blk *)np;

        if (blk_is_free(nb)) {
            size_t nt = blk_total(nb);

            if (nt >= MIN_BLOCK && nt <= (size_t)(g_end - np)) {
                sz += nt;
                blk_mark(a, sz, 1);
            }
        }
    }

    if (a->prev_size != 0 &&
        a->prev_size <= (size_t)((unsigned char *)a - g_base)) {
        Blk *pv = (Blk *)((unsigned char *)a - a->prev_size);

        if (blk_is_free(pv)) {
            size_t pt = blk_total(pv);

            if (pt >= MIN_BLOCK) {
                pt += sz;
                blk_mark(pv, pt, 1);
                a = pv;
                sz = pt;
            }
        }
    }

    {
        unsigned char *after = (unsigned char *)a + sz;

        if (after < g_end)
            ((Blk *)after)->prev_size = sz;
    }
}

/* Validate a user pointer and return its block header, or NULL. */
static Blk *checked_block(void *ptr)
{
    unsigned char *cp = (unsigned char *)ptr;
    size_t off;
    Blk *a;
    size_t t;

    if (!g_valid || ptr == NULL)
        return NULL;
    if (cp < g_base + HDR_SIZE || cp >= g_end)
        return NULL;
    off = (size_t)(cp - g_base) - HDR_SIZE;
    if ((off % GRAN) != 0)
        return NULL;
    a = (Blk *)(cp - HDR_SIZE);
    if (blk_is_free(a))
        return NULL; /* already free (double free is a no-op) */
    t = blk_total(a);
    if (t < MIN_BLOCK || t > (size_t)(g_end - (unsigned char *)a))
        return NULL;
    if (a->prev_size > (size_t)((unsigned char *)a - g_base))
        return NULL;
    if ((a->prev_size % GRAN) != 0)
        return NULL;
    return a;
}

/* ---- public API ------------------------------------------------------- */

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw, start, rawend, end;
    size_t total;

    g_base = NULL;
    g_end = NULL;
    g_valid = 0;

    if (pool == NULL)
        return;
    raw = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - raw)
        return;
    rawend = raw + pool_bytes;
    if (raw > UINTPTR_MAX - (GRAN - 1))
        return;
    start = (raw + (GRAN - 1)) & ~(uintptr_t)(GRAN - 1);
    end = rawend & ~(uintptr_t)(GRAN - 1);
    if (end <= start)
        return;
    total = (size_t)(end - start);
    total &= ~(GRAN - 1);
    if (total < MIN_BLOCK)
        return;

    g_base = (unsigned char *)start;
    g_end = g_base + total;

    {
        Blk *b = (Blk *)g_base;

        blk_mark(b, total, 1);
        b->prev_size = 0;
    }
    g_valid = 1;
}

void *allocator_malloc(size_t size)
{
    return alloc_core(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    return alloc_core(alignment, size);
}

void allocator_free(void *ptr)
{
    Blk *a = checked_block(ptr);

    if (a != NULL)
        release_block(a);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Blk *a;
    size_t need, cur_total, old_usable;

    if (ptr == NULL)
        return alloc_core(sizeof(void *), new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    a = checked_block(ptr);
    if (a == NULL)
        return NULL;
    if (!round_up_gran(new_size, &need))
        return NULL;
    if (need > SIZE_MAX - HDR_SIZE)
        return NULL;

    cur_total = blk_total(a);
    old_usable = cur_total - HDR_SIZE;

    if (need <= old_usable) {
        size_t remain = cur_total - (HDR_SIZE + need);

        if (remain < MIN_BLOCK)
            return ptr; /* nothing worth splitting off */

        {
            size_t new_total = HDR_SIZE + need;
            Blk *f = (Blk *)((unsigned char *)a + new_total);
            unsigned char *ap;

            blk_mark(a, new_total, 0);
            blk_mark(f, remain, 1);
            f->prev_size = new_total;

            ap = (unsigned char *)f + remain;
            if (ap < g_end) {
                Blk *nb = (Blk *)ap;

                if (blk_is_free(nb)) {
                    size_t nt = blk_total(nb);

                    if (nt >= MIN_BLOCK && nt <= (size_t)(g_end - ap)) {
                        remain += nt;
                        blk_mark(f, remain, 1);
                        ap = (unsigned char *)f + remain;
                    }
                }
                if (ap < g_end)
                    ((Blk *)ap)->prev_size = remain;
            }
        }
        return ptr;
    }

    /* grow: try to extend in place */
    {
        unsigned char *np0 = (unsigned char *)a + cur_total;
        size_t avail = cur_total;

        if (np0 < g_end) {
            Blk *nb = (Blk *)np0;

            if (blk_is_free(nb)) {
                size_t nt = blk_total(nb);

                if (nt >= MIN_BLOCK && nt <= (size_t)(g_end - np0))
                    avail += nt;
            }
        }

        if (avail >= HDR_SIZE + need) {
            size_t remain = avail - (HDR_SIZE + need);
            unsigned char *ap;

            if (remain < MIN_BLOCK) {
                blk_mark(a, avail, 0);
                ap = (unsigned char *)a + avail;
                if (ap < g_end)
                    ((Blk *)ap)->prev_size = avail;
            } else {
                size_t new_total = HDR_SIZE + need;
                Blk *f = (Blk *)((unsigned char *)a + new_total);

                blk_mark(a, new_total, 0);
                blk_mark(f, remain, 1);
                f->prev_size = new_total;
                ap = (unsigned char *)a + avail;
                if (ap < g_end)
                    ((Blk *)ap)->prev_size = remain;
            }
            return ptr;
        }
    }

    /* grow: move to a new block (original left untouched on failure) */
    {
        void *fresh = alloc_core(sizeof(void *), new_size);
        size_t copy;

        if (fresh == NULL)
            return NULL;
        copy = old_usable < new_size ? old_usable : new_size;
        if (copy > 0)
            memcpy(fresh, ptr, copy);
        allocator_free(ptr);
        return fresh;
    }
}
