#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Boundary-tag allocator over a caller-provided pool.
 *
 * Every block starts with a 16-byte header:
 *   word0: total block size (multiple of 16) | flag bits
 *   word1: aux (alignment for over-aligned blocks; for normal in-use
 *          blocks the header address, used as the payload's anchor word)
 * Flag bits in word0 low bits:
 *   bit0 PREV_FREE  - previous block (physically) is free
 *   bit1 IN_USE     - block is allocated
 *   bit2 ALIGNED    - payload was anchored for over-alignment
 * Free blocks additionally carry an 8-byte footer (duplicate of the size)
 * at their end, plus doubly-linked free-list links in their payload.
 *
 * Blocks are 16-aligned and headers are 16 bytes, so a normal payload is
 * always 16-byte aligned. Over-aligned requests allocate extra slack and
 * place an 8-byte anchor (holding the block header pointer) immediately
 * before the aligned payload, so allocator_free can find the block.
 *
 * The word immediately before ANY returned payload identifies the real
 * block header:
 *   - normal block: it is the header's aux word, set to the header address;
 *   - over-aligned block: it is the anchor word inside the block's slack.
 * This lets free/realloc recover the header in O(1) for either kind.
 *
 * Allocation policy: first fit over the free list, splitting blocks that
 * are large enough; free coalesces with both physical neighbors.
 */

#define ALIGNMENT     16u
#define HDR_SIZE      16u
#define FTR_SIZE      8u
#define MIN_BLOCK     48u

#define F_PREV_FREE   ((size_t)1 << 0)
#define F_IN_USE      ((size_t)1 << 1)
#define F_ALIGNED     ((size_t)1 << 2)
#define F_MASK        ((size_t)7)

typedef struct hdr {
    size_t size_and_flags;
    size_t aux;
} hdr_t;

typedef struct flinks {
    struct hdr *next;
    struct hdr *prev;
} flinks_t;

static unsigned char *pool_base;
static size_t         pool_len;
static int            initialized;
static hdr_t         *free_head;

static size_t align_up_sz(size_t x, size_t a)
{
    return (x + a - 1) & ~(a - 1);
}

static size_t bsize(const hdr_t *h)
{
    return h->size_and_flags & ~(size_t)F_MASK;
}

static int blk_in_use(const hdr_t *h)
{
    return (h->size_and_flags & F_IN_USE) != 0;
}

static int blk_prev_free(const hdr_t *h)
{
    return (h->size_and_flags & F_PREV_FREE) != 0;
}

static int blk_aligned(const hdr_t *h)
{
    return (h->size_and_flags & F_ALIGNED) != 0;
}

static hdr_t *hdr_of(void *p)
{
    return (hdr_t *)((unsigned char *)p - HDR_SIZE);
}

static void *payload_of(hdr_t *h)
{
    return (unsigned char *)h + HDR_SIZE;
}

/* Recover the real header from a pointer previously returned to the caller. */
static hdr_t *hdr_from_ptr(void *p)
{
    return *(hdr_t **)((unsigned char *)p - FTR_SIZE);
}

static flinks_t *links_of(hdr_t *h)
{
    return (flinks_t *)((unsigned char *)h + HDR_SIZE);
}

#define FOOTER(h) (*(size_t *)((unsigned char *)(h) + bsize(h) - FTR_SIZE))

static hdr_t *next_of(hdr_t *h)
{
    unsigned char *n = (unsigned char *)h + bsize(h);
    if (n >= pool_base + pool_len)
        return NULL;
    return (hdr_t *)n;
}

static void list_push(hdr_t *h)
{
    flinks_t *l = links_of(h);
    l->prev = NULL;
    l->next = free_head;
    if (free_head)
        links_of(free_head)->prev = h;
    free_head = h;
}

static void list_unlink(hdr_t *h)
{
    flinks_t *l = links_of(h);
    if (l->prev)
        links_of(l->prev)->next = l->next;
    else
        free_head = l->next;
    if (l->next)
        links_of(l->next)->prev = l->prev;
}

/* Mark a block free, coalesce, and insert it into the free list. */
static void free_block(hdr_t *h)
{
    int pf = blk_prev_free(h);
    int new_pf = 0;
    size_t size = bsize(h);
    hdr_t *nxt = next_of(h);

    if (nxt && !blk_in_use(nxt)) {
        list_unlink(nxt);
        size += bsize(nxt);
    }

    if (pf) {
        size_t psz = *(size_t *)((unsigned char *)h - FTR_SIZE);
        hdr_t *prev = (hdr_t *)((unsigned char *)h - psz);
        /* After the merge the surviving header is prev's, so the merged
           block's PREV_FREE bit must describe the block before prev, not
           the (now consumed) relation between prev and h. */
        new_pf = blk_prev_free(prev);
        list_unlink(prev);
        h = prev;
        size += psz;
    }

    h->size_and_flags = size | (new_pf ? (size_t)F_PREV_FREE : 0);
    h->aux = 0;
    FOOTER(h) = size;

    nxt = next_of(h);
    if (nxt)
        nxt->size_and_flags |= F_PREV_FREE;

    list_push(h);
}

/* Core first-fit allocation. Returns payload pointer or NULL. */
static void *malloc_impl(size_t size)
{
    size_t asize;
    hdr_t *f;

    if (!initialized)
        return NULL;
    if (size == 0)
        return NULL;
    if (size > pool_len)
        return NULL;
    if (size + HDR_SIZE < size)
        return NULL; /* overflow */

    asize = align_up_sz(size + HDR_SIZE, ALIGNMENT);
    if (asize < MIN_BLOCK)
        asize = MIN_BLOCK;

    for (f = free_head; f; f = links_of(f)->next) {
        size_t fs = bsize(f);
        size_t pf;

        if (fs < asize)
            continue;

        pf = f->size_and_flags & F_PREV_FREE;
        list_unlink(f);

        if (fs >= asize + MIN_BLOCK) {
            /* split: remainder stays free */
            hdr_t *rem = (hdr_t *)((unsigned char *)f + asize);
            hdr_t *rn;
            rem->size_and_flags = fs - asize; /* PREV_FREE = 0: f is in use */
            rem->aux = 0;
            FOOTER(rem) = fs - asize;
            rn = next_of(rem);
            if (rn)
                rn->size_and_flags |= F_PREV_FREE;
            list_push(rem);
            f->size_and_flags = asize | pf | F_IN_USE;
            f->aux = (size_t)f; /* anchor: header address */
        } else {
            hdr_t *n = next_of(f);
            f->size_and_flags = fs | pf | F_IN_USE;
            f->aux = (size_t)f; /* anchor: header address */
            if (n)
                n->size_and_flags &= ~(size_t)F_PREV_FREE;
        }
        return payload_of(f);
    }
    return NULL;
}

/* Allocation with explicit alignment (anchored-payload scheme). */
static void *alloc_aligned_impl(size_t alignment, size_t size)
{
    void *m;
    hdr_t *h;
    unsigned char *start;
    unsigned char *p;

    if (!initialized)
        return NULL;
    if (size == 0)
        return NULL;
    if (alignment < sizeof(void *) || alignment % sizeof(void *) != 0)
        return NULL; /* must be a multiple of sizeof(void*) */
    if (alignment & (alignment - 1))
        return NULL; /* not a power of two */
    if (alignment <= ALIGNMENT)
        return malloc_impl(size); /* payload is already 16-aligned */

    /* room for the payload plus worst-case slack plus the anchor word */
    if (size + alignment + FTR_SIZE < size)
        return NULL;
    m = malloc_impl(size + alignment + FTR_SIZE);
    if (!m)
        return NULL;

    h = hdr_of(m);
    start = (unsigned char *)h + HDR_SIZE;
    p = (unsigned char *)align_up_sz((uintptr_t)(start + FTR_SIZE), alignment);
    *(hdr_t **)(p - FTR_SIZE) = h; /* anchor: real header for free() */
    h->size_and_flags |= F_ALIGNED;
    h->aux = alignment;
    return p;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base;
    uintptr_t end;

    initialized = 0;
    free_head = NULL;
    pool_base = NULL;
    pool_len = 0;

    if (!pool || pool_bytes < MIN_BLOCK)
        return;

    base = ((uintptr_t)pool + ALIGNMENT - 1) & ~((uintptr_t)ALIGNMENT - 1);
    end = (uintptr_t)pool + pool_bytes;
    if (end <= base)
        return;

    pool_len = (size_t)((end - base) & ~((uintptr_t)ALIGNMENT - 1));
    if (pool_len < MIN_BLOCK)
        return;

    pool_base = (unsigned char *)base;
    {
        hdr_t *h = (hdr_t *)pool_base;
        h->size_and_flags = pool_len; /* PREV_FREE = 0, not in use */
        h->aux = 0;
        FOOTER(h) = pool_len;
        links_of(h)->next = NULL;
        links_of(h)->prev = NULL;
        free_head = h;
    }
    initialized = 1;
}

void *allocator_malloc(size_t size)
{
    return malloc_impl(size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    return alloc_aligned_impl(alignment, size);
}

void allocator_free(void *ptr)
{
    hdr_t *h;

    if (!ptr || !initialized)
        return;
    if ((unsigned char *)ptr < pool_base + HDR_SIZE ||
        (unsigned char *)ptr >= pool_base + pool_len)
        return; /* outside the pool: ignore */

    h = hdr_from_ptr(ptr);
    if ((unsigned char *)h < pool_base ||
        (unsigned char *)h + HDR_SIZE > pool_base + pool_len)
        return; /* corrupt anchor: ignore */

    if (!blk_in_use(h))
        return; /* double free or corrupt: ignore */
    if (bsize(h) < MIN_BLOCK ||
        (unsigned char *)h + bsize(h) > pool_base + pool_len)
        return; /* corrupt header: ignore */

    free_block(h);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    hdr_t *h;
    int aligned;
    unsigned char *user;
    size_t front;
    size_t cap;
    size_t bs;
    hdr_t *nxt;
    void *np;

    if (!ptr)
        return allocator_malloc(new_size);
    if (!initialized)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > pool_len)
        return NULL; /* cannot fit; also avoids size arithmetic overflow */

    h = hdr_from_ptr(ptr);
    if ((unsigned char *)h < pool_base ||
        (unsigned char *)h + HDR_SIZE > pool_base + pool_len)
        return NULL; /* corrupt anchor */
    aligned = blk_aligned(h);
    if (!blk_in_use(h))
        return NULL;

    bs = bsize(h);
    user = aligned ? (unsigned char *)ptr
                   : (unsigned char *)h + HDR_SIZE;
    front = (size_t)(user - (unsigned char *)h);
    cap = bs - front;

    if (cap >= new_size)
        return ptr; /* current block already big enough */

    /* try to grow in place by absorbing a free physical successor */
    nxt = next_of(h);
    if (nxt && !blk_in_use(nxt)) {
        size_t comb = bs + bsize(nxt);
        size_t nb = align_up_sz(new_size + front, ALIGNMENT);
        if (nb < MIN_BLOCK)
            nb = MIN_BLOCK;
        if (comb >= nb) {
            size_t pf = h->size_and_flags & F_PREV_FREE;
            list_unlink(nxt);
            if (comb - nb >= MIN_BLOCK) {
                hdr_t *rem = (hdr_t *)((unsigned char *)h + nb);
                hdr_t *rn;
                rem->size_and_flags = comb - nb; /* PREV_FREE = 0 */
                rem->aux = 0;
                FOOTER(rem) = comb - nb;
                rn = next_of(rem);
                if (rn)
                    rn->size_and_flags |= F_PREV_FREE;
                list_push(rem);
                h->size_and_flags = nb | pf | F_IN_USE |
                                    (aligned ? F_ALIGNED : 0);
            } else {
                hdr_t *nn;
                h->size_and_flags = comb | pf | F_IN_USE |
                                    (aligned ? F_ALIGNED : 0);
                nn = next_of(h);
                if (nn)
                    nn->size_and_flags &= ~(size_t)F_PREV_FREE;
            }
            return ptr;
        }
    }

    /* move: allocate elsewhere, copy, free the old block */
    np = aligned ? alloc_aligned_impl(h->aux, new_size)
                 : malloc_impl(new_size);
    if (!np)
        return NULL;
    memcpy(np, ptr, cap < new_size ? cap : new_size);
    allocator_free(ptr);
    return np;
}
