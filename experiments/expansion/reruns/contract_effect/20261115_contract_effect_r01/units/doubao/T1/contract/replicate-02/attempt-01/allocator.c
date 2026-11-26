#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into blocks kept in a doubly linked list in address
 * order.  Every block (free or allocated) carries a header inside the pool;
 * the only module-own state outside the pool is the static list head and the
 * recorded pool size.  No system allocator, threads, signals or atomics are
 * used.
 *
 * All headers are 16-byte aligned and all usable sizes are multiples of 16,
 * so every returned pointer is at least 16-byte aligned (which satisfies the
 * >= sizeof(void*) requirement of allocator_malloc).
 */

#define BASE_ALIGN  ((size_t)16)
#define MIN_USABLE  ((size_t)16)

typedef struct blk {
    size_t size;        /* usable bytes following this header (multiple of 16) */
    size_t used;        /* 1 = allocated, 0 = free */
    struct blk *next;   /* next block in address order */
    struct blk *prev;   /* previous block in address order */
} blk_t;

#define HDR_SIZE    ((size_t)sizeof(blk_t))

static blk_t *g_head;
static size_t g_pool_total;   /* total managed bytes, headers included */

static size_t round_up_16(size_t n)
{
    return (n + (BASE_ALIGN - 1u)) & ~(BASE_ALIGN - 1u);
}

static char *align_up_ptr(char *p, size_t alignment)
{
    uintptr_t a = (uintptr_t)p;
    a = (a + (uintptr_t)(alignment - 1u)) & ~(uintptr_t)(alignment - 1u);
    return (char *)a;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_head = NULL;
    g_pool_total = 0;

    if (pool == NULL) {
        return;
    }

    uintptr_t raw = (uintptr_t)pool;
    uintptr_t base = (raw + (uintptr_t)(BASE_ALIGN - 1u))
                   & ~(uintptr_t)(BASE_ALIGN - 1u);
    if (base < raw || pool_bytes < (size_t)(base - raw)) {
        return;
    }

    size_t avail = pool_bytes - (size_t)(base - raw);
    avail &= ~(BASE_ALIGN - 1u);
    if (avail < HDR_SIZE + MIN_USABLE) {
        return;
    }

    blk_t *b = (blk_t *)base;
    b->size = avail - HDR_SIZE;
    b->used = 0;
    b->next = NULL;
    b->prev = NULL;

    g_head = b;
    g_pool_total = avail;
}

/* Link nb immediately after b in the address-ordered list. */
static void insert_after(blk_t *b, blk_t *nb)
{
    nb->prev = b;
    nb->next = b->next;
    if (b->next != NULL) {
        b->next->prev = nb;
    }
    b->next = nb;
}

/*
 * b is a block whose current usable size is >= need.  Carve off the tail as
 * a free block when the remainder can hold a header plus a minimal block.
 */
static void split_tail(blk_t *b, size_t need)
{
    size_t rem = b->size - need;
    if (rem < HDR_SIZE + MIN_USABLE) {
        return;
    }

    blk_t *nb = (blk_t *)((char *)b + HDR_SIZE + need);
    nb->size = rem - HDR_SIZE;
    nb->used = 0;
    insert_after(b, nb);
    b->size = need;
}

static void *do_alloc(size_t need)
{
    if (need == 0) {
        return NULL;
    }

    for (blk_t *b = g_head; b != NULL; b = b->next) {
        if (!b->used && b->size >= need) {
            b->used = 1;
            split_tail(b, need);
            return (char *)b + HDR_SIZE;
        }
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    if (size == 0) {
        return NULL;
    }
    if (size > g_pool_total) {
        return NULL;
    }
    return do_alloc(round_up_16(size));
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (size == 0) {
        return NULL;
    }
    /* alignment must be a power of two (reject 0 explicitly) ... */
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return NULL;
    }
    /* ... and a multiple of sizeof(void *). */
    if (alignment < sizeof(void *) || (alignment % sizeof(void *)) != 0) {
        return NULL;
    }
    if (size > g_pool_total || alignment > g_pool_total) {
        return NULL;
    }

    size_t need = round_up_16(size);

    for (blk_t *b = g_head; b != NULL; b = b->next) {
        if (b->used) {
            continue;
        }

        char *base = (char *)b;
        char *end = base + HDR_SIZE + b->size;

        /* User pointer must be aligned; its header sits HDR_SIZE before it. */
        char *p = align_up_ptr(base + HDR_SIZE, alignment);
        char *hb = p - HDR_SIZE;
        size_t gap = (size_t)(hb - base);

        /*
         * A non-zero leading gap must itself become a valid free block.  If
         * it is too small for a header, push the user pointer forward by one
         * more alignment step (gap then grows by >= alignment).
         */
        if (gap != 0 && gap < HDR_SIZE + MIN_USABLE) {
            p += alignment;
            hb = p - HDR_SIZE;
            gap += alignment;
        }

        if (p >= end || (size_t)(end - p) < need) {
            continue;
        }

        blk_t *old_next = b->next;

        if (gap == 0) {
            /* The existing header already yields an aligned user pointer. */
            b->used = 1;
            split_tail(b, need);
            return p;
        }

        /* Leading region becomes a free block. */
        blk_t *lead = b;
        lead->used = 0;
        lead->size = gap - HDR_SIZE;

        blk_t *ab = (blk_t *)hb;
        lead->next = ab;
        ab->prev = lead;
        ab->used = 1;

        size_t trail = (size_t)(end - p) - need;
        if (trail >= HDR_SIZE + MIN_USABLE) {
            ab->size = need;

            blk_t *tb = (blk_t *)(p + need);
            tb->size = trail - HDR_SIZE;
            tb->used = 0;
            tb->prev = ab;
            tb->next = old_next;
            ab->next = tb;
            if (old_next != NULL) {
                old_next->prev = tb;
            }
        } else {
            /* Trailing sliver cannot hold a block; hand it to the allocator. */
            ab->size = (size_t)(end - hb) - HDR_SIZE;
            ab->next = old_next;
            if (old_next != NULL) {
                old_next->prev = ab;
            }
        }

        return p;
    }

    return NULL;
}

void allocator_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }

    blk_t *b = (blk_t *)((char *)ptr - HDR_SIZE);
    b->used = 0;

    /* Coalesce with the next block when it is free. */
    if (b->next != NULL && !b->next->used) {
        blk_t *n = b->next;
        b->size += HDR_SIZE + n->size;
        b->next = n->next;
        if (n->next != NULL) {
            n->next->prev = b;
        }
    }

    /* Coalesce with the previous block when it is free. */
    if (b->prev != NULL && !b->prev->used) {
        blk_t *p = b->prev;
        p->size += HDR_SIZE + b->size;
        p->next = b->next;
        if (b->next != NULL) {
            b->next->prev = p;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    blk_t *b = (blk_t *)((char *)ptr - HDR_SIZE);
    size_t need = round_up_16(new_size);

    /* Existing block already covers the request (content stays untouched). */
    if (need <= b->size) {
        return ptr;
    }

    /* Try to grow in place by absorbing the adjacent free block. */
    if (b->next != NULL && !b->next->used) {
        blk_t *n = b->next;
        size_t combined = b->size + HDR_SIZE + n->size;
        if (combined >= need) {
            b->size = combined;
            b->next = n->next;
            if (n->next != NULL) {
                n->next->prev = b;
            }
            split_tail(b, need);
            return ptr;
        }
    }

    /* Relocate: on failure the original block must remain unchanged. */
    void *np = do_alloc(need);
    if (np == NULL) {
        return NULL;
    }
    memcpy(np, ptr, b->size);
    allocator_free(ptr);
    return np;
}
