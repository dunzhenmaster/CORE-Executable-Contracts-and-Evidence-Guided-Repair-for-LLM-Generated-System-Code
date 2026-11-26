/*
 * Fixed-pool allocator.
 *
 * Design
 * ------
 * The caller-provided pool is carved into contiguous blocks.  Every block
 * begins with a 16-byte header:
 *
 *      [0]  size_t  total block size in bytes (multiple of 8) | in-use bit
 *      [8]  size_t  usable payload capacity in bytes
 *
 * and a size_t footer at its very end holding the total size (no flags).  The
 * footer lets free() walk backwards to the preceding block, so adjacent free
 * blocks can be coalesced.
 *
 * The payload of a block does not have to sit at a fixed offset from the block
 * start (aligned allocations may need padding).  Immediately before the payload
 * sits a size_t holding the distance from the payload back to the block start,
 * which is what free() uses to recover the block header from a user pointer.
 *
 * Free blocks store the explicit free-list links inside their own (unused)
 * payload area:
 *
 *      [0]   size | 0
 *      [16]  next offset from pool start (NIL if none)
 *      [24]  prev offset from pool start (NIL if none)
 *      [end-8] total size
 *
 * hence the minimum block size of 40 bytes.  All bookkeeping lives inside the
 * pool itself; there are no calls to the C library allocator, no threads, no
 * atomics and no file system use.
 */

#include <stddef.h>
#include <stdint.h>

#include "allocator.h"

#define HDR_SIZE   16u /* block header: size+flags, capacity        */
#define OFF_SIZE    8u /* offset word immediately before the payload */
#define FTR_SIZE    8u /* footer holding the total block size       */
#define MIN_BLOCK  40u /* smallest block that can also hold links   */
#define NIL        ((size_t)-1)
#define DEF_ALIGN  16u /* alignment offered by allocator_malloc     */

static unsigned char *g_start;          /* first byte of managed pool  */
static unsigned char *g_end;            /* one past the last pool byte */
static size_t g_free_head = NIL;        /* head of free list (offset)  */

/* ------------------------------------------------------------------------- */
/* unaligned little-endian size_t access (no aliasing / alignment issues)     */
/* ------------------------------------------------------------------------- */

static size_t load_sz(const void *p)
{
    const unsigned char *s = (const unsigned char *)p;
    size_t v = 0;
    size_t i;

    for (i = 0; i < sizeof(size_t); i++) {
        v |= (size_t)s[i] << (8u * i);
    }
    return v;
}

static void store_sz(void *p, size_t v)
{
    unsigned char *d = (unsigned char *)p;
    size_t i;

    for (i = 0; i < sizeof(size_t); i++) {
        d[i] = (unsigned char)((v >> (8u * i)) & 0xFFu);
    }
}

/* ------------------------------------------------------------------------- */
/* header helpers                                                             */
/* ------------------------------------------------------------------------- */

static size_t blk_size(const unsigned char *b)
{
    return load_sz(b) & ~(size_t)7u;
}

static int blk_inuse(const unsigned char *b)
{
    return (int)(load_sz(b) & 1u);
}

static size_t blk_cap(const unsigned char *b)
{
    return load_sz(b + 8);
}

/* Write size/flags, footer and capacity for block b. */
static void blk_set(unsigned char *b, size_t total, size_t cap, int inuse)
{
    store_sz(b, total | (size_t)(inuse ? 1u : 0u));
    store_sz(b + 8, cap);
    store_sz(b + total - FTR_SIZE, total);
}

static size_t align_up(size_t v, size_t a)
{
    return (v + (a - 1u)) & ~(a - 1u);
}

/* ------------------------------------------------------------------------- */
/* free list (offsets from g_start)                                           */
/* ------------------------------------------------------------------------- */

static void fl_insert(unsigned char *b)
{
    store_sz(b + HDR_SIZE, g_free_head);
    store_sz(b + HDR_SIZE + 8, NIL);
    if (g_free_head != NIL) {
        store_sz(g_start + g_free_head + HDR_SIZE + 8, (size_t)(b - g_start));
    }
    g_free_head = (size_t)(b - g_start);
}

static void fl_remove(unsigned char *b)
{
    size_t next = load_sz(b + HDR_SIZE);
    size_t prev = load_sz(b + HDR_SIZE + 8);

    if (prev != NIL) {
        store_sz(g_start + prev + HDR_SIZE, next);
    } else {
        g_free_head = next;
    }
    if (next != NIL) {
        store_sz(g_start + next + HDR_SIZE + 8, prev);
    }
}

/* ------------------------------------------------------------------------- */
/* coalescing insert of a block that is already marked free                   */
/* ------------------------------------------------------------------------- */

static void block_release(unsigned char *b)
{
    size_t total = blk_size(b);

    /* merge with the following block when it is free */
    {
        unsigned char *n = b + total;

        if (n < g_end && !blk_inuse(n)) {
            size_t nsz = blk_size(n);

            if (nsz >= MIN_BLOCK && n + nsz <= g_end) {
                fl_remove(n);
                total += nsz;
            }
        }
    }

    /* merge with the preceding block when it is free */
    if (b > g_start) {
        size_t psz = load_sz(b - FTR_SIZE);

        if (psz >= MIN_BLOCK && (size_t)(b - g_start) >= psz) {
            unsigned char *p = b - psz;

            if (!blk_inuse(p)) {
                fl_remove(p);
                b = p;
                total += psz;
            }
        }
    }

    store_sz(b, total);                    /* in-use bit cleared */
    store_sz(b + total - FTR_SIZE, total);
    fl_insert(b);
}

/* ------------------------------------------------------------------------- */
/* carving an aligned/ordinary block out of free block f                      */
/* ------------------------------------------------------------------------- */

struct plan {
    unsigned char *blk;   /* start of the block to hand out              */
    size_t gap;           /* padding between header end and offset word  */
    size_t total;         /* total size of that block                     */
    size_t trailing;      /* left-over free bytes behind it (0 or >= MIN) */
};

static int plan_carve(unsigned char *f, size_t align, size_t need,
                      struct plan *p)
{
    size_t fsize = blk_size(f);
    size_t payload_off = HDR_SIZE + OFF_SIZE; /* 24 */
    size_t lead = 0;
    size_t used;
    unsigned char *b;
    size_t gap;
    size_t total;

    if (f < g_start || f + fsize > g_end || fsize < MIN_BLOCK) {
        return 0;
    }

    if (align > OFF_SIZE) {
        size_t mis = (size_t)(((uintptr_t)f + payload_off) % (uintptr_t)align);

        lead = mis ? align - mis : 0;
        if (lead & 7u) {
            return 0;
        }
    }

    if (lead >= MIN_BLOCK) {
        /* split off a leading free fragment of exactly "lead" bytes */
        b = f + lead;
        gap = 0;
    } else {
        /* absorb the small leading gap into this allocation */
        b = f;
        gap = lead;
    }

    total = payload_off + gap + need + FTR_SIZE;
    if (total < need || gap > fsize || need > fsize) {
        return 0;
    }

    /* The leading fragment (if any) also consumes room inside f. */
    used = (size_t)(b - f) + total;
    if (used > fsize) {
        return 0;
    }

    p->blk = b;
    p->gap = gap;
    p->total = total;
    p->trailing = fsize - used;
    if (p->trailing != 0 && p->trailing < MIN_BLOCK) {
        p->total = total + p->trailing;   /* absorb the short tail as well */
        p->trailing = 0;
    }
    return 1;
}

static void *carve(unsigned char *f, const struct plan *p, size_t need)
{
    size_t payload_off = HDR_SIZE + OFF_SIZE + p->gap;
    unsigned char *payload = p->blk + payload_off;

    fl_remove(f);

    /* Mark the outgoing block as allocated first, so that the fragment
     * bookkeeping below can never merge with it. */
    blk_set(p->blk, p->total, p->total - payload_off - FTR_SIZE, 1);
    store_sz(payload - 8, payload_off);

    if (p->trailing != 0) {
        unsigned char *t = p->blk + p->total;

        blk_set(t, p->trailing, 0, 0);
        block_release(t);
    }

    if (p->blk != f) {
        size_t lsz = (size_t)(p->blk - f);

        blk_set(f, lsz, 0, 0);
        block_release(f);
    }

    (void)need;
    return payload;
}

static void *alloc_common(size_t align, size_t need)
{
    size_t off;

    if (!g_start) {
        return NULL;
    }

    for (off = g_free_head; off != NIL; off = load_sz(g_start + off + HDR_SIZE)) {
        unsigned char *f = g_start + off;
        struct plan p;

        if (plan_carve(f, align, need, &p)) {
            return carve(f, &p, need);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* public API                                                                 */
/* ------------------------------------------------------------------------- */

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t s;
    uintptr_t e;
    size_t total;

    g_start = NULL;
    g_end = NULL;
    g_free_head = NIL;

    if (pool == NULL || pool_bytes < MIN_BLOCK + 16u) {
        return;
    }

    s = ((uintptr_t)pool + 15u) & ~(uintptr_t)15u;
    e = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)7u;

    if (e <= s || (size_t)(e - s) < MIN_BLOCK) {
        return;
    }

    g_start = (unsigned char *)s;
    g_end = (unsigned char *)e;

    total = (size_t)(e - s);
    blk_set(g_start, total, 0, 0);
    fl_insert(g_start);
}

void *allocator_malloc(size_t size)
{
    size_t need;

    if (size == 0) {
        return NULL;
    }
    need = align_up(size, 8u);
    if (need < size) {          /* size_t overflow */
        return NULL;
    }
    return alloc_common(DEF_ALIGN, need);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t need;

    if (size == 0) {
        return NULL;
    }
    if (alignment < sizeof(void *)) {
        return NULL;
    }
    if ((alignment & (alignment - 1u)) != 0) {   /* power of two */
        return NULL;
    }
    if (alignment % sizeof(void *) != 0) {
        return NULL;
    }
    need = align_up(size, 8u);
    if (need < size) {
        return NULL;
    }
    if (alignment > (size_t)(g_end - g_start)) {   /* cannot ever fit */
        return NULL;
    }
    return alloc_common(alignment, need);
}

/* Recover the block header from a user pointer; NULL if implausible. */
static unsigned char *block_of(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    size_t off;
    unsigned char *b;
    size_t total;

    if (!g_start || p < g_start + HDR_SIZE + OFF_SIZE || p >= g_end) {
        return NULL;
    }
    off = load_sz(p - 8);
    if (off < HDR_SIZE + OFF_SIZE || (off & 7u) != 0) {
        return NULL;
    }
    if ((size_t)(p - g_start) < off) {
        return NULL;
    }
    b = p - off;
    if (!blk_inuse(b)) {
        return NULL;
    }
    total = blk_size(b);
    if (total < MIN_BLOCK || b + total > g_end) {
        return NULL;
    }
    if (blk_cap(b) != total - off - FTR_SIZE) {
        return NULL;
    }
    return b;
}

void allocator_free(void *ptr)
{
    unsigned char *b;

    if (ptr == NULL) {
        return;
    }
    b = block_of(ptr);
    if (b == NULL) {
        return;
    }
    store_sz(b, blk_size(b));    /* clear in-use bit */
    block_release(b);
}

/* Try to satisfy `need` in place by swallowing the next free block. */
static int try_grow(unsigned char *b, size_t need)
{
    size_t total = blk_size(b);
    size_t cap = blk_cap(b);
    size_t off = total - FTR_SIZE - cap;
    unsigned char *n = b + total;
    size_t nsz;
    size_t new_total;
    size_t extra;

    if (n >= g_end || blk_inuse(n)) {
        return 0;
    }
    nsz = blk_size(n);
    if (nsz < MIN_BLOCK || n + nsz > g_end) {
        return 0;
    }
    new_total = total + nsz;
    if (new_total - FTR_SIZE - off < need) {
        return 0;
    }

    fl_remove(n);
    extra = (new_total - FTR_SIZE - off) - need;
    if (extra >= MIN_BLOCK) {
        unsigned char *t = b + (new_total - extra);

        new_total -= extra;
        blk_set(b, new_total, need, 1);
        store_sz(b + off - 8, off);
        blk_set(t, extra, 0, 0);
        block_release(t);
    } else {
        blk_set(b, new_total, new_total - FTR_SIZE - off, 1);
        store_sz(b + off - 8, off);
    }
    return 1;
}

/* Shrink a block in place when the surplus is large enough to be useful. */
static int try_shrink(unsigned char *b, size_t need)
{
    size_t total = blk_size(b);
    size_t cap = blk_cap(b);
    size_t off = total - FTR_SIZE - cap;
    size_t diff;
    size_t new_total;

    if (cap < need) {
        return 0;
    }
    diff = cap - need;
    if (diff < MIN_BLOCK) {
        return 0;
    }
    new_total = total - diff;
    if (new_total < MIN_BLOCK) {
        return 0;
    }
    blk_set(b, new_total, need, 1);
    store_sz(b + off - 8, off);
    {
        unsigned char *t = b + new_total;

        blk_set(t, diff, 0, 0);
        block_release(t);
    }
    return 1;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *b;
    size_t cap;
    size_t need;
    void *fresh;
    size_t copy;
    size_t i;
    unsigned char *dst;
    const unsigned char *src;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    b = block_of(ptr);
    if (b == NULL) {
        return NULL;
    }
    cap = blk_cap(b);
    need = align_up(new_size, 8u);
    if (need < new_size) {
        return NULL;
    }

    if (need <= cap) {
        (void)try_shrink(b, need);
        return ptr;
    }
    if (try_grow(b, need)) {
        return ptr;
    }

    fresh = allocator_malloc(new_size);
    if (fresh == NULL) {
        return NULL;   /* original block untouched */
    }
    copy = cap < new_size ? cap : new_size;
    dst = (unsigned char *)fresh;
    src = (const unsigned char *)ptr;
    for (i = 0; i < copy; i++) {
        dst[i] = src[i];
    }
    allocator_free(ptr);
    return fresh;
}
