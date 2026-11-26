#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator, implicit block list with boundary tags.
 *
 * Block layout:
 *
 *      [ header (HDR_BYTES) ][ payload ... ][ footer (FTR_BYTES) ]
 *
 *   header.total : size of the whole block (header+payload+footer),
 *                  always a multiple of BLOCK_ALIGN (16).
 *   header.used  : 0 = free, 1 = live.
 *   footer       : copy of header.total, so the preceding block can be
 *                  found when coalescing on free.
 *
 * All block headers are 16-byte aligned inside the pool, so a payload
 * starts at block+HDR_BYTES and is 16-byte aligned; that satisfies
 * allocator_malloc's alignment guarantee.  The usable heap is carved out
 * of the pool rounded to 16 on both ends, so the last block also ends on
 * a 16-byte boundary and every total stays a multiple of 16.
 *
 * Over-aligned requests: the payload start p may fall behind the natural
 * payload start (alignment slack).  When slack > 0 a one-word record is
 * stored at p - HDR_BYTES holding (slack | 1); free/realloc use it to
 * locate the real header.  Real header totals are multiples of 16, so
 * bit 0 cleanly distinguishes the two cases.  No memory outside the pool
 * and no system allocator is ever touched; all state lives in two
 * static pointers below.
 */

typedef struct {
    size_t total;
    size_t used;
} hdr_t;

#define BLOCK_ALIGN ((size_t)16)
#define HDR_BYTES   (sizeof(hdr_t))       /* 16 on LP64 */
#define FTR_BYTES   (sizeof(size_t))
#define MIN_SPLIT   (2 * BLOCK_ALIGN)     /* smallest free block we create */

static unsigned char *g_first;    /* first block header, NULL when unusable */
static unsigned char *g_heap_end; /* one past last usable byte, 16-aligned  */

static size_t up16(size_t n)
{
    return (n + BLOCK_ALIGN - 1) & ~(BLOCK_ALIGN - 1);
}

static unsigned char *align_up2(unsigned char *p, size_t a)
{
    uintptr_t v = (uintptr_t)p;
    uintptr_t r = v % a;
    if (r != 0)
        v += a - r;
    return (unsigned char *)v;
}

static void put_footer(hdr_t *h)
{
    *(size_t *)((unsigned char *)h + h->total - FTR_BYTES) = h->total;
}

static size_t get_footer(const hdr_t *h)
{
    return *(const size_t *)((const unsigned char *)h + h->total - FTR_BYTES);
}

/*
 * Map a user pointer back to its block header, or NULL if it does not
 * look like a live block of this allocator (covers free(NULL)-style
 * misuse, double free, and foreign pointers without dereferencing
 * anything outside the pool).
 */
static hdr_t *resolve(void *ptr)
{
    unsigned char *p;
    size_t w;
    uintptr_t hbu;
    hdr_t *h;
    size_t total;

    if (g_first == NULL)
        return NULL;
    p = (unsigned char *)ptr;
    if (p < g_first + HDR_BYTES || p >= g_heap_end)
        return NULL;

    w = *(size_t *)(p - HDR_BYTES);
    hbu = (uintptr_t)p - HDR_BYTES;
    if (w & (size_t)1)
        hbu -= w & ~(size_t)1; /* alignment-slack record -> real header */

    if (hbu < (uintptr_t)g_first || hbu >= (uintptr_t)g_heap_end)
        return NULL;
    if ((hbu - (uintptr_t)g_first) % BLOCK_ALIGN != 0)
        return NULL;

    h = (hdr_t *)hbu;
    total = h->total;
    if (total < MIN_SPLIT || total % BLOCK_ALIGN != 0)
        return NULL;
    if (hbu + total > (uintptr_t)g_heap_end)
        return NULL;
    if (get_footer(h) != total)
        return NULL;
    if (h->used != 1)
        return NULL;
    return h;
}

/* Merge h with free neighbours on both sides (h must be free). */
static void coalesce(hdr_t *h)
{
    for (;;) {
        uintptr_t nb = (uintptr_t)h + h->total;
        hdr_t *n;
        if (nb >= (uintptr_t)g_heap_end)
            break;
        n = (hdr_t *)nb;
        if (n->used != 0)
            break;
        if (n->total < MIN_SPLIT || n->total % BLOCK_ALIGN != 0 ||
            nb + n->total > (uintptr_t)g_heap_end)
            break; /* defensive: never absorb anything malformed */
        h->total += n->total;
        put_footer(h);
    }
    if ((uintptr_t)h > (uintptr_t)g_first) {
        size_t pt = *(size_t *)((unsigned char *)h - FTR_BYTES);
        if (pt >= MIN_SPLIT && pt % BLOCK_ALIGN == 0 &&
            (uintptr_t)h - pt >= (uintptr_t)g_first) {
            hdr_t *prev = (hdr_t *)((unsigned char *)h - pt);
            if (prev->used == 0 && prev->total == pt) {
                prev->total += h->total;
                put_footer(prev);
            }
        }
    }
}

/*
 * Carve an allocation out of free block h: user data starts at p
 * (already aligned), the block is shrunk to fit and the remainder, when
 * large enough, becomes a new free block.  When p sits behind the
 * natural payload start, drop the slack record just below p.
 */
static void *place(hdr_t *h, unsigned char *p, size_t size)
{
    unsigned char *hb = (unsigned char *)h;
    size_t total = h->total;
    size_t off = (size_t)(p - hb);
    size_t t = up16(off + size + FTR_BYTES);
    size_t rem;

    if (t > total) /* cannot happen after the fit check; defensive */
        t = total;
    rem = total - t;
    if (rem != 0 && rem < MIN_SPLIT) {
        t = total;
        rem = 0;
    }
    h->total = t;
    h->used = 1;
    put_footer(h);
    if (rem != 0) {
        hdr_t *nh = (hdr_t *)(hb + t);
        nh->total = rem;
        nh->used = 0;
        put_footer(nh);
    }
    if (off != HDR_BYTES)
        *(size_t *)(p - HDR_BYTES) = (off - HDR_BYTES) | (size_t)1;
    return p;
}

/* First fit over the block list. align must be a power of two >= 16. */
static void *heap_alloc(size_t align, size_t size)
{
    unsigned char *hb;
    size_t heap;

    if (g_first == NULL || size == 0)
        return NULL;
    heap = (size_t)(g_heap_end - g_first);
    if (size > heap) /* also keeps the fit check below overflow-free */
        return NULL;
    if (align < BLOCK_ALIGN)
        align = BLOCK_ALIGN;

    hb = g_first;
    while (hb < g_heap_end) {
        hdr_t *h = (hdr_t *)hb;
        if (h->used == 0) {
            unsigned char *p = align_up2(hb + HDR_BYTES, align);
            if ((uintptr_t)p + size + FTR_BYTES <= (uintptr_t)hb + h->total)
                return place(h, p, size);
        }
        hb += h->total;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t lo, hi;
    hdr_t *h;

    g_first = NULL;
    g_heap_end = NULL;
    if (pool == NULL)
        return;
    lo = ((uintptr_t)pool + BLOCK_ALIGN - 1) & ~(BLOCK_ALIGN - 1);
    hi = ((uintptr_t)pool + pool_bytes) & ~(BLOCK_ALIGN - 1);
    if (hi < lo || hi - lo < HDR_BYTES + FTR_BYTES)
        return;
    g_first = (unsigned char *)lo;
    g_heap_end = (unsigned char *)hi;
    h = (hdr_t *)g_first;
    h->total = (size_t)(hi - lo);
    h->used = 0;
    put_footer(h);
}

void *allocator_malloc(size_t size)
{
    return heap_alloc(BLOCK_ALIGN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    return heap_alloc(alignment, size);
}

void allocator_free(void *ptr)
{
    hdr_t *h = resolve(ptr);
    if (h == NULL)
        return;
    h->used = 0;
    coalesce(h);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    hdr_t *h;
    unsigned char *hb, *p;
    size_t total, off, room, heap;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    h = resolve(ptr);
    if (h == NULL)
        return NULL;

    hb = (unsigned char *)h;
    p = (unsigned char *)ptr;
    total = h->total;
    off = (size_t)(p - hb);
    room = total - off - FTR_BYTES;
    heap = (size_t)(g_heap_end - g_first);
    if (new_size > heap) /* nothing in the pool can ever hold it */
        return NULL;

    if (new_size <= room) {
        /* Fits as is; give back the tail when it is worth a block. */
        size_t t2 = up16(off + new_size + FTR_BYTES);
        if (t2 < total && total - t2 >= MIN_SPLIT) {
            hdr_t *nh = (hdr_t *)(hb + t2);
            nh->total = total - t2;
            nh->used = 0;
            put_footer(nh);
            h->total = t2;
            put_footer(h);
            coalesce(nh);
        }
        return p;
    }

    {
        /* Grow in place by absorbing following free block(s). */
        size_t need = up16(off + new_size + FTR_BYTES);
        size_t t = total;
        while (t < need) {
            uintptr_t nb = (uintptr_t)hb + t;
            hdr_t *n;
            if (nb >= (uintptr_t)g_heap_end)
                break;
            n = (hdr_t *)nb;
            if (n->used != 0)
                break;
            if (n->total < MIN_SPLIT || n->total % BLOCK_ALIGN != 0 ||
                nb + n->total > (uintptr_t)g_heap_end)
                break;
            t += n->total;
        }
        if (t >= need) {
            size_t rem = t - need;
            if (rem >= MIN_SPLIT) {
                hdr_t *nh = (hdr_t *)(hb + need);
                nh->total = rem;
                nh->used = 0;
                put_footer(nh);
                h->total = need;
            } else {
                h->total = t;
            }
            put_footer(h);
            return p;
        }
    }

    {
        /* Move: allocate first so failure leaves the original intact. */
        size_t ncopy = new_size < room ? new_size : room;
        void *np = allocator_malloc(new_size);
        if (np == NULL)
            return NULL;
        memcpy(np, p, ncopy);
        allocator_free(ptr);
        return np;
    }
}
