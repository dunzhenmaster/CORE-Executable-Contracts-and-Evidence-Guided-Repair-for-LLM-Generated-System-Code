#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Free-list allocator over a caller-provided pool.
 *
 * Block layout:
 *   Free block:  [ size_t size (total block bytes incl. header) ][ next ptr ... ]
 *   Busy block, normal:    [ size_t size ][ NULL ][ payload ... ]
 *   Busy block, aligned:   [ size_t size ][ void *real_start ][ payload ... ]
 *     where payload is at (real_start + HDR + alignment - 1) rounded down,
 *     i.e. the header immediately precedes the (aligned) payload, and
 *     real_start points back to the true start of the carved block so free()
 *     can recover the whole region for coalescing.
 */

typedef struct free_blk {
    size_t size;            /* total bytes of this free block */
    struct free_blk *next;
} free_blk;

typedef struct {
    size_t size;            /* total bytes carved for this allocation */
    void *real_start;       /* block start if aligned, NULL if normal */
} hdr;

#define HDR_SZ ((size_t)sizeof(hdr))
#define MIN_SPLIT (HDR_SZ + 16)

static free_blk *free_list;
static unsigned char *pool_lo;   /* aligned start of managed region */
static unsigned char *pool_hi;   /* one past the end */

static size_t align_up(size_t v, size_t a) {
    return (v + (a - 1)) & ~(a - 1);
}

static void insert_free(free_blk *blk) {
    blk->next = free_list;
    free_list = blk;
}

/* Coalesce blk with any adjacent free neighbors. blk must not be in the list. */
static void coalesce(free_blk *blk) {
    unsigned char *bs = (unsigned char *)blk;
    unsigned char *be = bs + blk->size;
    free_blk **pp = &free_list;
    while (*pp) {
        free_blk *f = *pp;
        unsigned char *fs = (unsigned char *)f;
        unsigned char *fe = fs + f->size;
        if (fe == bs) {          /* f directly before blk */
            blk->size += f->size;
            blk = (free_blk *)fs;
            bs = fs;
            be = bs + blk->size;
            *pp = f->next;
        } else if (be == fs) {   /* f directly after blk */
            blk->size += f->size;
            be = bs + blk->size;
            *pp = f->next;
        } else {
            pp = &f->next;
        }
    }
    insert_free(blk);
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned = (start + 15u) & ~(uintptr_t)15u;
    if (pool_bytes <= (size_t)(aligned - start) + sizeof(free_blk)) {
        free_list = NULL;
        pool_lo = pool_hi = NULL;
        return;
    }
    pool_lo = (unsigned char *)aligned;
    pool_hi = pool_lo + (pool_bytes - (size_t)(aligned - start));
    free_blk *blk = (free_blk *)pool_lo;
    blk->size = (size_t)(pool_hi - pool_lo);
    blk->next = NULL;
    free_list = blk;
}

void *allocator_malloc(size_t size) {
    if (size == 0) return NULL;
    size_t need = align_up(size, 16);
    if (need < 16) need = 16;

    free_blk **pp = &free_list;
    while (*pp) {
        free_blk *f = *pp;
        if (f->size >= HDR_SZ + need) {
            size_t leftover = f->size - (HDR_SZ + need);
            if (leftover >= MIN_SPLIT) {
                free_blk *rest = (free_blk *)((unsigned char *)f + HDR_SZ + need);
                rest->size = leftover;
                rest->next = f->next;
                *pp = rest;
                hdr *h = (hdr *)f;
                h->size = HDR_SZ + need;
                h->real_start = NULL;
                return (unsigned char *)h + HDR_SZ;
            } else {
                *pp = f->next;
                hdr *h = (hdr *)f;
                h->size = f->size;
                h->real_start = NULL;
                return (unsigned char *)h + HDR_SZ;
            }
        }
        pp = &f->next;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0) return NULL;
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL; /* must be a power of two >= sizeof(void*) */

    size_t need = align_up(size, 16);
    if (need < 16) need = 16;

    free_blk **pp = &free_list;
    while (*pp) {
        free_blk *f = *pp;
        uintptr_t payload = (uintptr_t)f + HDR_SZ;
        payload = align_up(payload, alignment);
        size_t before = (size_t)(payload - (uintptr_t)f);
        if (f->size >= before + need) {
            size_t after = f->size - before - need;
            unsigned char *blk_start = (unsigned char *)f;
            size_t blk_total = before + need; /* portion consumed by this alloc */

            /* remove f from list; reinsert any splinters around it */
            *pp = f->next;
            if (before >= MIN_SPLIT) {
                free_blk *head = (free_blk *)blk_start;
                head->size = before;
                insert_free(head);
            } else {
                blk_start = (unsigned char *)f; /* waste the prefix */
                blk_total = f->size - after;
            }
            if (after >= MIN_SPLIT) {
                free_blk *tail = (free_blk *)(blk_start + blk_total);
                tail->size = after;
                insert_free(tail);
            } else {
                blk_total = f->size - (size_t)(blk_start - (unsigned char *)f);
            }

            /* header sits immediately before the aligned payload */
            hdr *h = (hdr *)(payload - HDR_SZ);
            h->size = blk_total;
            h->real_start = blk_start;
            return (void *)payload;
        }
        pp = &f->next;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (!ptr) return;
    hdr *h = (hdr *)((unsigned char *)ptr - HDR_SZ);
    unsigned char *blk_start = h->real_start
        ? (unsigned char *)h->real_start
        : (unsigned char *)h;
    free_blk *blk = (free_blk *)blk_start;
    blk->size = h->size;
    blk->next = NULL;
    coalesce(blk);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) { allocator_free(ptr); return NULL; }

    hdr *h = (hdr *)((unsigned char *)ptr - HDR_SZ);
    size_t old_payload = h->size - HDR_SZ;

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    size_t copy = old_payload < new_size ? old_payload : new_size;
    memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
