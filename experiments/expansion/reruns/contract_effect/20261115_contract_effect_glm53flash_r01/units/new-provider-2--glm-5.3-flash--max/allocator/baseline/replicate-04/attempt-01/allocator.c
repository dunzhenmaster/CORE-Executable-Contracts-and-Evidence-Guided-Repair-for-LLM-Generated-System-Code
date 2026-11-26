#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into blocks that tile the usable region exactly.
 * Every block starts at an ALIGN-aligned address and has a 16-byte header:
 *
 *   header_t                 payload (block_total - HDR_SIZE bytes)
 *   [prev_size | size+flags][ user data ... ]
 *
 * `size` stores the total block size (header included, multiple of ALIGN)
 * ORed with flag bits:
 *   FLAG_FREE      this block is free
 *   FLAG_PREVFREE  the physically preceding block is free, so this header's
 *                  prev_size is valid and holds that block's total size
 *
 * The region ends with a one-header sentinel block that is always marked
 * used, so every block has a valid successor header inside the pool.
 * Allocation is first fit over the physical block list; freeing coalesces
 * with both neighbours. All bookkeeping lives in the pool itself plus three
 * module-static pointers; the system allocator is never used.
 */

typedef struct header {
    size_t prev_size;
    size_t size;
} header_t;

#define ALIGN         ((size_t)16)
#define MIN_BLOCK     ((size_t)32)
#define FLAG_FREE     ((size_t)1)
#define FLAG_PREVFREE ((size_t)2)
#define FLAG_MASK     ((size_t)3)
#define HDR_SIZE      (((sizeof(header_t) + ALIGN - 1) / ALIGN) * ALIGN)

static char     *g_start;    /* first block in the region */
static header_t *g_sentinel; /* end marker, never allocated */
static size_t    g_heap;     /* block bytes available: g_sentinel - g_start */

static size_t round_up(size_t n, size_t a)
{
    return (n + a - 1) / a * a;
}

static size_t blk_size(const header_t *h)
{
    return h->size & ~FLAG_MASK;
}

static header_t *next_blk(header_t *h)
{
    return (header_t *)((char *)h + (ptrdiff_t)blk_size(h));
}

/* Validate a user pointer and map it back to its block header. */
static header_t *user_header(void *ptr)
{
    if (g_start == NULL || g_sentinel == NULL)
        return NULL;
    uintptr_t u = (uintptr_t)ptr;
    if (u % ALIGN != 0)
        return NULL;
    if (u < (uintptr_t)g_start + HDR_SIZE || u >= (uintptr_t)g_sentinel)
        return NULL;
    header_t *h = (header_t *)(u - HDR_SIZE);
    size_t sz = blk_size(h);
    if (sz < MIN_BLOCK || sz > g_heap)
        return NULL;
    if ((char *)h + (ptrdiff_t)sz > (char *)g_sentinel)
        return NULL;
    return h;
}

static header_t *find_free(size_t need)
{
    for (header_t *h = (header_t *)g_start;
         (char *)h < (char *)g_sentinel; h = next_blk(h)) {
        size_t sz = blk_size(h);
        if (sz == 0)
            return NULL; /* corrupted list; do not loop forever */
        if ((h->size & FLAG_FREE) != 0 && sz >= need)
            return h;
    }
    return NULL;
}

/* Turn a free block into a used block of `need` bytes, keeping the tail
 * free when the remainder is large enough to be a block of its own. */
static void claim_block(header_t *h, size_t need)
{
    size_t sz = blk_size(h);
    size_t pf = h->size & FLAG_PREVFREE;
    header_t *after = (header_t *)((char *)h + (ptrdiff_t)sz);

    if (sz - need >= MIN_BLOCK) {
        header_t *rest = (header_t *)((char *)h + (ptrdiff_t)need);
        h->size = need | pf; /* used; predecessor unchanged */
        rest->prev_size = need;
        rest->size = (sz - need) | FLAG_FREE; /* predecessor now used */
        after->prev_size = sz - need;
        after->size |= FLAG_PREVFREE;
    } else {
        h->size = sz | pf;
        after->prev_size = sz;
        after->size &= ~FLAG_PREVFREE;
    }
}

/* Mark a used block free, coalescing with free neighbours. */
static void release_block(header_t *h)
{
    size_t sz = blk_size(h);
    size_t pf = h->size & FLAG_PREVFREE;
    header_t *next = next_blk(h);

    if ((char *)next < (char *)g_sentinel && (next->size & FLAG_FREE) != 0)
        sz += blk_size(next); /* absorb the following free block */

    header_t *m = h;
    if (pf != 0) {
        m = (header_t *)((char *)h - (ptrdiff_t)h->prev_size);
        sz += blk_size(m); /* absorb the preceding free block */
        pf = m->size & FLAG_PREVFREE;
    }
    m->size = sz | FLAG_FREE | pf;
    header_t *after = (header_t *)((char *)m + (ptrdiff_t)sz);
    after->prev_size = sz;
    after->size |= FLAG_PREVFREE;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_start = NULL;
    g_sentinel = NULL;
    g_heap = 0;
    if (pool == NULL)
        return;

    uintptr_t p = (uintptr_t)pool;
    uintptr_t start = (p + ALIGN - 1) & ~(ALIGN - 1);
    uintptr_t end = (p + pool_bytes) & ~(uintptr_t)(ALIGN - 1);
    if (end <= start || pool_bytes < 2 * ALIGN + MIN_BLOCK)
        return;

    uintptr_t sent = end - HDR_SIZE;
    size_t heap = (size_t)(sent - start);
    if (heap < MIN_BLOCK)
        return;

    g_start = (char *)start;
    g_sentinel = (header_t *)sent;
    g_heap = heap;

    header_t *first = (header_t *)g_start;
    first->prev_size = 0;
    first->size = heap | FLAG_FREE;
    g_sentinel->prev_size = heap;
    g_sentinel->size = HDR_SIZE | FLAG_PREVFREE;
}

void *allocator_malloc(size_t size)
{
    if (g_heap == 0)
        return NULL;
    if (size == 0)
        size = 1;
    if (size > g_heap)
        return NULL;
    size_t need = HDR_SIZE + round_up(size, ALIGN);
    if (need > g_heap)
        return NULL;
    header_t *h = find_free(need);
    if (h == NULL)
        return NULL;
    claim_block(h, need);
    return (char *)h + HDR_SIZE;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_heap == 0)
        return NULL;
    if (size == 0)
        size = 1;
    if (size > g_heap)
        return NULL;

    size_t a = (alignment == 0) ? ALIGN : alignment;
    if (a < ALIGN)
        a = ALIGN;
    if (a > g_heap)
        return NULL;
    if ((a & (a - 1)) != 0) { /* over-align to the next power of two */
        if (a > (SIZE_MAX / 2))
            return NULL;
        size_t p2 = ALIGN;
        while (p2 < a)
            p2 <<= 1;
        a = p2;
    }

    size_t s16 = round_up(size, ALIGN);
    /* Slack covers shifting the payload up to one `a` step plus the front
     * block that the shift may leave behind. */
    size_t need = HDR_SIZE + s16 + a + 3 * ALIGN;
    if (need < s16 || need > g_heap) /* overflow / too large */
        return NULL;

    header_t *h = find_free(need);
    if (h == NULL)
        return NULL;

    size_t total = blk_size(h);
    char *base = (char *)h;
    char *payload = NULL;
    size_t front = 0;

    /* Pick the payload address: ALIGN-stepped offsets keep block starts
     * ALIGN-aligned; a non-zero shift must leave a valid front block. */
    for (size_t k = 0; k <= a / ALIGN + 2; k++) {
        char *cand = base + HDR_SIZE + (ptrdiff_t)(ALIGN * k);
        if (((uintptr_t)cand % a) != 0)
            continue;
        size_t f = (size_t)(cand - base) - HDR_SIZE;
        if (f != 0 && f < MIN_BLOCK)
            continue;
        if (total - f < HDR_SIZE + s16)
            continue;
        payload = cand;
        front = f;
        break;
    }
    if (payload == NULL)
        return NULL;

    size_t pf = h->size & FLAG_PREVFREE;
    header_t *u;
    size_t used_total;
    if (front != 0) {
        h->size = front | FLAG_FREE | pf; /* free block left in front */
        u = (header_t *)(payload - HDR_SIZE);
        u->prev_size = front;
        pf = FLAG_PREVFREE; /* u's predecessor (the front block) is free */
        used_total = total - front;
    } else {
        u = h;
        used_total = total;
    }

    size_t body = HDR_SIZE + s16;
    header_t *after = (header_t *)((char *)u + (ptrdiff_t)used_total);
    if (used_total - body >= MIN_BLOCK) {
        header_t *rest = (header_t *)((char *)u + (ptrdiff_t)body);
        u->size = body | pf;
        rest->prev_size = body;
        rest->size = (used_total - body) | FLAG_FREE;
        after->prev_size = used_total - body;
        after->size |= FLAG_PREVFREE;
    } else {
        u->size = used_total | pf;
        after->prev_size = used_total;
        after->size &= ~FLAG_PREVFREE;
    }
    return payload;
}

void allocator_free(void *ptr)
{
    header_t *h = user_header(ptr);
    if (h == NULL)
        return;
    if ((h->size & FLAG_FREE) != 0)
        return; /* ignore double free */
    release_block(h);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    header_t *h = user_header(ptr);
    if (h == NULL)
        return NULL;
    if ((h->size & FLAG_FREE) != 0)
        return NULL; /* refuse to operate on freed blocks */
    if (new_size > g_heap)
        return NULL;

    size_t sz = blk_size(h);
    size_t old_payload = sz - HDR_SIZE;
    size_t n16 = round_up(new_size, ALIGN);
    size_t need = HDR_SIZE + n16;

    if (n16 <= old_payload) { /* shrink (or same size) */
        size_t rest_size = sz - need;
        if (rest_size >= MIN_BLOCK) {
            size_t pf = h->size & FLAG_PREVFREE;
            header_t *after = (header_t *)((char *)h + (ptrdiff_t)sz);
            header_t *rest = (header_t *)((char *)h + (ptrdiff_t)need);
            size_t merge = rest_size;
            if ((char *)after < (char *)g_sentinel &&
                (after->size & FLAG_FREE) != 0)
                merge += blk_size(after);
            h->size = need | pf;
            rest->prev_size = need;
            rest->size = merge | FLAG_FREE;
            header_t *tail = (header_t *)((char *)rest + (ptrdiff_t)merge);
            tail->prev_size = merge;
            tail->size |= FLAG_PREVFREE;
        }
        return ptr;
    }

    /* Grow in place when the following block is free and large enough. */
    header_t *next = next_blk(h);
    if ((char *)next < (char *)g_sentinel && (next->size & FLAG_FREE) != 0) {
        size_t combined = sz + blk_size(next);
        if (combined >= need) {
            header_t *after = (header_t *)((char *)h + (ptrdiff_t)combined);
            size_t pf = h->size & FLAG_PREVFREE;
            size_t rest_size = combined - need;
            if (rest_size >= MIN_BLOCK) {
                header_t *rest = (header_t *)((char *)h + (ptrdiff_t)need);
                h->size = need | pf;
                rest->prev_size = need;
                rest->size = rest_size | FLAG_FREE;
                after->prev_size = rest_size;
                after->size |= FLAG_PREVFREE;
            } else {
                h->size = combined | pf;
                after->prev_size = combined;
                after->size &= ~FLAG_PREVFREE;
            }
            return ptr;
        }
    }

    /* Otherwise move: allocate, copy, release the old block. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL; /* old block stays valid */
    memcpy(np, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return np;
}
