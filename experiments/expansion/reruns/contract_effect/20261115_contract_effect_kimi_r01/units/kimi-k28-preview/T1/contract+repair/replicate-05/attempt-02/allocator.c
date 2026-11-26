#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator: first-fit free list with block splitting and
 * coalescing of adjacent free blocks. All bookkeeping lives in static
 * variables or inside the pool itself; no system allocator is used.
 *
 * Block layout (all block boundaries kept 16-byte aligned):
 *   [ size_t size | payload ... ]
 *   size  = total block size in bytes, including the header (multiple of 16)
 *   payload starts at (char*)block + HEADER
 * A free block stores a `next` pointer at the start of its payload.
 */

#define HEADER ((size_t)16) /* 8-byte size field + padding to 16 */
#define MIN_BLOCK ((size_t)32) /* header + room for a free-list next ptr */

typedef struct blk {
    size_t size; /* total bytes incl. header, multiple of 16, >= MIN_BLOCK */
    struct blk *next; /* used only while the block is free */
} blk_t;

static char *g_pool_base; /* first managed byte (16-aligned) */
static char *g_pool_end;  /* one past the last managed byte */
static blk_t *g_free;     /* singly linked free list (unsorted) */

static size_t align_up(size_t v, size_t a) { return (v + (a - 1)) & ~(a - 1); }

static int is_pow2(size_t v) { return v != 0 && (v & (v - 1)) == 0; }

/* Coalesce: merge physically adjacent free blocks until no merge is possible.
 * Single pass per call: for each free block, keep absorbing the free block
 * that starts exactly at its end. Runs in O(n) per call instead of O(n^2). */
static void coalesce(void) {
    int any_merged = 1;
    while (any_merged) {
        any_merged = 0;
        for (blk_t **pp = &g_free; *pp != NULL; ) {
            blk_t *a = *pp;
            char *a_end = (char *)a + a->size;
            int absorbed = 0;
            blk_t **qb = &g_free;
            while (*qb != NULL) {
                blk_t *b = *qb;
                if (b != a && (char *)b == a_end) {
                    a->size += b->size;
                    *qb = b->next; /* unlink b */
                    any_merged = 1;
                    absorbed = 1;
                    break;
                }
                qb = &(*qb)->next;
            }
            if (!absorbed) pp = &(*pp)->next;
            /* if absorbed, re-examine the same a (it may absorb another) */
        }
    }
}

/* Insert a free block into the list and coalesce neighbours. */
static void release(blk_t *b) {
    b->next = g_free;
    g_free = b;
    coalesce();
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_free = NULL;
    g_pool_base = NULL;
    g_pool_end = NULL;
    if (pool == NULL || pool_bytes < MIN_BLOCK) return;

    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned = (start + 15u) & ~(uintptr_t)15u;
    if (aligned >= start + pool_bytes) return;

    g_pool_base = (char *)aligned;
    g_pool_end = (char *)start + pool_bytes;
    /* keep the managed region a multiple of 16 */
    g_pool_end = (char *)((uintptr_t)g_pool_end & ~(uintptr_t)15u);
    if (g_pool_end <= g_pool_base) {
        g_pool_base = NULL;
        g_pool_end = NULL;
        return;
    }

    blk_t *b = (blk_t *)g_pool_base;
    b->size = (size_t)(g_pool_end - g_pool_base);
    b->next = NULL;
    g_free = b;
}

void *allocator_malloc(size_t size) {
    if (size == 0 || g_pool_base == NULL) return NULL;

    size_t need = align_up(size + HEADER, 16);
    if (need < MIN_BLOCK) need = MIN_BLOCK;

    blk_t **pp = &g_free;
    while (*pp != NULL) {
        blk_t *b = *pp;
        if (b->size >= need) {
            /* split off the tail if it can hold a block */
            if (b->size - need >= MIN_BLOCK) {
                blk_t *rem = (blk_t *)((char *)b + need);
                rem->size = b->size - need;
                rem->next = b->next;
                *pp = rem;
                b->size = need;
            } else {
                *pp = b->next;
            }
            return (char *)b + HEADER;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || g_pool_base == NULL) return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void*) */
    if (!is_pow2(alignment) || alignment < sizeof(void *)) return NULL;
    /* alignment == sizeof(void*) is satisfied by any 16-aligned block */
    if (alignment <= 16) return allocator_malloc(size);

    blk_t **pp = &g_free;
    while (*pp != NULL) {
        blk_t *b = *pp;
        char *blk_start = (char *)b;
        char *blk_end = blk_start + b->size;
        /* place payload at the first aligned address whose header fits */
        uintptr_t p = ((uintptr_t)blk_start + HEADER + (alignment - 1)) &
                      ~(uintptr_t)(alignment - 1);
        char *payload = (char *)p;
        char *hdr = payload - HEADER;
        size_t need = align_up(size + HEADER, 16);
        if (need < MIN_BLOCK) need = MIN_BLOCK;
        if (payload + need <= blk_end) {
            /* carve: leading [blk_start, hdr), payload block, trailing */
            size_t lead = (size_t)(hdr - blk_start);
            size_t trail = (size_t)(blk_end - (payload + need));
            *pp = b->next; /* remove b from free list */
            if (trail >= MIN_BLOCK) {
                blk_t *t = (blk_t *)(payload + need);
                t->size = trail;
                release(t);
            }
            if (lead >= MIN_BLOCK) {
                blk_t *l = (blk_t *)blk_start;
                l->size = lead;
                release(l);
            }
            /* Write the header of the returned block so allocator_free and
             * allocator_realloc can read a valid size at payload - HEADER.
             * Without this, the size field held payload bytes (e.g. 0x22..),
             * corrupting the free list and overlapping live ranges. */
            blk_t *nb = (blk_t *)hdr;
            nb->size = need;
            return payload;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (ptr == NULL || g_pool_base == NULL) return;
    blk_t *b = (blk_t *)((char *)ptr - HEADER);
    release(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (g_pool_base == NULL) return NULL;

    blk_t *b = (blk_t *)((char *)ptr - HEADER);
    size_t old_payload = b->size - HEADER;

    if (new_size <= old_payload) {
        /* shrink in place if the remainder can hold a free block */
        size_t need = align_up(new_size + HEADER, 16);
        if (need < MIN_BLOCK) need = MIN_BLOCK;
        if (b->size - need >= MIN_BLOCK) {
            blk_t *rem = (blk_t *)((char *)b + need);
            rem->size = b->size - need;
            b->size = need;
            release(rem);
        }
        return ptr;
    }

    /* try to grow into a physically adjacent free block */
    size_t need = align_up(new_size + HEADER, 16);
    char *b_end = (char *)b + b->size;
    blk_t **pp = &g_free;
    while (*pp != NULL) {
        blk_t *n = *pp;
        if ((char *)n == b_end) {
            if (b->size + n->size >= need) {
                *pp = n->next; /* consume the neighbour */
                b->size += n->size;
                if (b->size - need >= MIN_BLOCK) {
                    blk_t *rem = (blk_t *)((char *)b + need);
                    rem->size = b->size - need;
                    b->size = need;
                    release(rem);
                }
                return ptr;
            }
            break; /* adjacent but too small; do not skip over a gap */
        }
        pp = &(*pp)->next;
    }

    /* move */
    void *nbuf = allocator_malloc(new_size);
    if (nbuf == NULL) return NULL; /* original block untouched */
    memcpy(nbuf, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return nbuf;
}
