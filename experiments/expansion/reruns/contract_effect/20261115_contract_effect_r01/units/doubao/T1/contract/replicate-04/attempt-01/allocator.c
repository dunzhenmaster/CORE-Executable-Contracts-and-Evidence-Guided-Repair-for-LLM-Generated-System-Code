#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator using an implicit free list.
 *
 * Every user pointer has a 16-byte header immediately before it:
 *   +-------------------+
 *   | size_t size       |  payload size in bytes
 *   | size_t flags      |  1 = free, 0 = allocated
 *   +-------------------+
 *   | payload (16B ...) |
 *   +-------------------+
 * Blocks are physically contiguous inside the pool; the next block is
 * reached by walking past the current one, so freeing can coalesce with
 * both neighbours.  All bookkeeping lives inside the caller's pool.
 */

#define HDR_SIZE     16u
#define ALIGNMENT    16u
#define MIN_PAYLOAD  16u
#define FLAG_FREE    ((size_t)1)

typedef struct {
    size_t size;   /* usable payload bytes following this header */
    size_t flags;  /* FLAG_FREE or 0 */
} hdr_t;

static unsigned char *g_base;
static unsigned char *g_end;

static size_t align_up_16(size_t x)
{
    return (x + (ALIGNMENT - 1u)) & ~(size_t)(ALIGNMENT - 1u);
}

static unsigned char *hdr_payload(hdr_t *h)
{
    return (unsigned char *)h + HDR_SIZE;
}

static unsigned char *hdr_end(hdr_t *h)
{
    return hdr_payload(h) + h->size;
}

static hdr_t *next_hdr(hdr_t *h)
{
    return (hdr_t *)hdr_end(h);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start = ((uintptr_t)pool + (ALIGNMENT - 1u)) &
                      ~(uintptr_t)(ALIGNMENT - 1u);
    uintptr_t finish = ((uintptr_t)pool + pool_bytes) &
                       ~(uintptr_t)(ALIGNMENT - 1u);

    g_base = (unsigned char *)start;
    g_end = (unsigned char *)finish;

    if (g_end <= g_base + HDR_SIZE) {
        /* No room for even one block; leave an empty pool. */
        g_base = NULL;
        g_end = NULL;
        return;
    }

    hdr_t *h = (hdr_t *)g_base;
    h->size = (size_t)(g_end - g_base) - HDR_SIZE;
    h->flags = FLAG_FREE;
}

/* First-fit search for a free block whose payload is at least need bytes. */
static hdr_t *find_free(size_t need)
{
    hdr_t *h = (hdr_t *)g_base;
    while ((unsigned char *)h < g_end) {
        if (h->flags == FLAG_FREE && h->size >= need)
            return h;
        h = next_hdr(h);
    }
    return NULL;
}

/* Mark h allocated with payload need, splitting off a free tail if viable. */
static void use_block(hdr_t *h, size_t need)
{
    size_t remainder = h->size - need;
    if (remainder >= HDR_SIZE + MIN_PAYLOAD) {
        hdr_t *tail = (hdr_t *)(hdr_payload(h) + need);
        tail->size = remainder - HDR_SIZE;
        tail->flags = FLAG_FREE;
        h->size = need;
    }
    h->flags = 0;
}

void *allocator_malloc(size_t size)
{
    if (g_base == NULL || size == 0)
        return NULL;

    size_t need = align_up_16(size);
    if (need < size)                 /* overflow */
        return NULL;

    hdr_t *h = find_free(need);
    if (h == NULL)
        return NULL;

    use_block(h, need);
    return hdr_payload(h);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_base == NULL || size == 0)
        return NULL;

    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1u)) != 0)
        return NULL;
    if ((alignment % sizeof(void *)) != 0)
        return NULL;

    size_t need = align_up_16(size);
    if (need < size)                 /* overflow */
        return NULL;

    hdr_t *b = (hdr_t *)g_base;
    while ((unsigned char *)b < g_end) {
        if (b->flags != FLAG_FREE) {
            b = next_hdr(b);
            continue;
        }

        unsigned char *block_end = hdr_end(b);
        /* Candidate user pointer, aligned inside this free block. */
        unsigned char *p = (unsigned char *)
            (((uintptr_t)hdr_payload(b) + (alignment - 1u)) &
             ~(uintptr_t)(alignment - 1u));
        unsigned char *new_hdr = p - HDR_SIZE;

        /*
         * The gap between this block's header and the shifted header must
         * either be zero (reuse the header in place) or large enough to
         * hold its own free block; advance to the next alignment slot.
         */
        while (new_hdr != (unsigned char *)b &&
               (size_t)(new_hdr - (unsigned char *)b) < HDR_SIZE + MIN_PAYLOAD) {
            p += alignment;
            new_hdr = p - HDR_SIZE;
        }

        if (p + need > block_end) {
            b = next_hdr(b);
            continue;
        }

        /* Leading gap becomes its own free block. */
        if (new_hdr != (unsigned char *)b) {
            hdr_t *gap = b;
            gap->size = (size_t)(new_hdr - (unsigned char *)b) - HDR_SIZE;
            gap->flags = FLAG_FREE;
        }

        hdr_t *used = (hdr_t *)new_hdr;
        used->flags = 0;

        /* Trailing remainder: split a free tail or absorb it. */
        unsigned char *used_end = p + need;
        if ((size_t)(block_end - used_end) >= HDR_SIZE + MIN_PAYLOAD) {
            hdr_t *tail = (hdr_t *)used_end;
            tail->size = (size_t)(block_end - used_end) - HDR_SIZE;
            tail->flags = FLAG_FREE;
            used->size = need;
        } else {
            used->size = (size_t)(block_end - new_hdr) - HDR_SIZE;
        }

        return p;
    }

    return NULL;
}

/* Coalesce free block h with every adjacent free block following it. */
static void coalesce_forward(hdr_t *h)
{
    unsigned char *end = hdr_end(h);
    while (end < g_end) {
        hdr_t *n = (hdr_t *)end;
        if (n->flags != FLAG_FREE)
            break;
        h->size += HDR_SIZE + n->size;
        end = hdr_end(h);
    }
}

void allocator_free(void *ptr)
{
    if (ptr == NULL)
        return;

    hdr_t *h = (hdr_t *)((unsigned char *)ptr - HDR_SIZE);
    if ((unsigned char *)h < g_base || (unsigned char *)h >= g_end)
        return;
    if (h->flags == FLAG_FREE)
        return;                      /* double free guard */

    h->flags = FLAG_FREE;
    coalesce_forward(h);

    /* Find the physically previous block by walking the implicit list. */
    hdr_t *prev = NULL;
    hdr_t *cur = (hdr_t *)g_base;
    while ((unsigned char *)cur != (unsigned char *)h) {
        prev = cur;
        cur = next_hdr(cur);
    }
    if (prev != NULL && prev->flags == FLAG_FREE)
        prev->size += HDR_SIZE + h->size;
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    hdr_t *h = (hdr_t *)((unsigned char *)ptr - HDR_SIZE);
    size_t old_size = h->size;
    size_t need = align_up_16(new_size);
    if (need < new_size)             /* overflow */
        return NULL;

    if (need <= old_size) {
        /* Shrink (or same size): split a free tail when worthwhile. */
        size_t remainder = old_size - need;
        if (remainder >= HDR_SIZE + MIN_PAYLOAD) {
            hdr_t *tail = (hdr_t *)(hdr_payload(h) + need);
            tail->size = remainder - HDR_SIZE;
            tail->flags = FLAG_FREE;
            h->size = need;
            coalesce_forward(tail);
        }
        return ptr;
    }

    /* Try to grow in place by absorbing adjacent free block(s). */
    unsigned char *end = hdr_end(h);
    if (end < g_end) {
        hdr_t *scan = (hdr_t *)end;
        size_t available = old_size;
        while ((unsigned char *)scan < g_end && scan->flags == FLAG_FREE) {
            available += HDR_SIZE + scan->size;
            scan = next_hdr(scan);
        }
        if (available >= need) {
            h->size = (size_t)((unsigned char *)scan - hdr_payload(h));
            h->flags = 0;
            use_block(h, need);      /* split off any remaining free tail */
            return ptr;
        }
    }

    /* Cannot extend: allocate elsewhere, copy, then release the old block. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;                 /* original block left untouched */

    size_t copy_bytes = old_size < new_size ? old_size : new_size;
    memcpy(np, ptr, copy_bytes);
    allocator_free(ptr);
    return np;
}
