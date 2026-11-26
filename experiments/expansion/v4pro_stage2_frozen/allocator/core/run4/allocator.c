/*
 * allocator.c -- fixed-pool boundary-tag allocator.
 *
 * Layout of the pool (after aligning pool base/end to 16 bytes):
 *
 *   [ start sentinel (16B, used) ]
 *   [ free/used blocks ...      ]
 *   [ end sentinel   (16B, used) ]
 *
 * Every block has a 16-byte header immediately before its payload:
 *   size : payload size, always a multiple of 16; low bit = used flag
 *   prev : payload size of the previous block in the chain
 * A block's total span is sizeof(block_t) + payload.  Because the base is
 * 16-byte aligned, every payload size is a multiple of 16, and the header
 * is 16 bytes, every block address is 16-byte aligned and every payload
 * pointer is 16-byte aligned (hence aligned to sizeof(void*) and to any
 * valid power-of-two alignment >= 16 up to 2^63 via internal offsetting).
 *
 * All bookkeeping lives inside the pool plus two static pointers.  No
 * system allocator, no threads, no atomics, no file system.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct block {
    size_t size; /* payload bytes (multiple of 16), bit 0 set when used */
    size_t prev; /* payload bytes of the previous block in the chain */
} block_t;

_Static_assert(sizeof(block_t) == 16, "block header must be 16 bytes");

#define BLOCK_USED ((size_t)1u)
#define MIN_PAYLOAD ((size_t)16u)

static block_t *g_base; /* start sentinel, NULL when no pool is recorded */
static uintptr_t g_end; /* one-past-the-end address of the aligned pool */

static size_t payload_of(const block_t *b) { return b->size & ~BLOCK_USED; }
static int block_free(const block_t *b) { return (b->size & BLOCK_USED) == 0; }

/* Round n up to a multiple of 16 without overflow; returns 0 on overflow. */
static size_t round16(size_t n) {
    if (n > (size_t)-1 - 15u) return 0;
    return (n + 15u) & ~(size_t)15u;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_base = NULL;
    g_end = 0;
    if (pool == NULL || pool_bytes == 0) return;

    uintptr_t u = (uintptr_t)pool;
    if (pool_bytes > (uintptr_t)-1 - u) return;
    uintptr_t e = (u + pool_bytes) & ~(uintptr_t)15u;
    uintptr_t b = (u + 15u) & ~(uintptr_t)15u;
    /* Need room for both sentinels and one (possibly zero-payload) free
       block header so the block chain stays walkable. */
    if (e < b || e - b < 3 * sizeof(block_t)) return;

    block_t *s0 = (block_t *)b;
    block_t *s1 = (block_t *)(e - sizeof(block_t));
    s0->size = BLOCK_USED;
    s0->prev = 0;
    s1->size = BLOCK_USED;
    s1->prev = 0;

    uintptr_t span = e - b;
    block_t *f = (block_t *)(b + sizeof(block_t));
    f->size = (size_t)(span - 3 * sizeof(block_t)); /* free, may be 0 */
    f->prev = 0;
    s1->prev = f->size;

    g_base = s0;
    g_end = e;
}

/* Carve `need` bytes out of free block `blk`, first-fit done by caller. */
static void *carve(block_t *blk, size_t p, size_t need) {
    blk->size = need | BLOCK_USED;
    if (p - need >= sizeof(block_t)) {
        block_t *n = (block_t *)((uintptr_t)blk + sizeof(block_t) + p);
        block_t *r = (block_t *)((uintptr_t)blk + sizeof(block_t) + need);
        r->size = p - need - sizeof(block_t); /* free, may be 0 */
        r->prev = need;
        n->prev = r->size;
    }
    return (void *)((uintptr_t)blk + sizeof(block_t));
}

void *allocator_malloc(size_t size) {
    if (g_base == NULL || size == 0) return NULL;
    size_t need = round16(size);
    if (need == 0) return NULL;

    for (block_t *blk = g_base; (uintptr_t)blk < g_end;
         blk = (block_t *)((uintptr_t)blk + sizeof(block_t) + payload_of(blk))) {
        if (!block_free(blk)) continue;
        size_t p = payload_of(blk);
        if (p < need) continue;
        return carve(blk, p, need);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (g_base == NULL || size == 0) return NULL;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) return NULL;
    if (alignment % sizeof(void *) != 0) return NULL;
    size_t need = round16(size);
    if (need == 0) return NULL;
    uintptr_t mask = (uintptr_t)(alignment - 1);

    for (block_t *blk = g_base; (uintptr_t)blk < g_end;
         blk = (block_t *)((uintptr_t)blk + sizeof(block_t) + payload_of(blk))) {
        if (!block_free(blk)) continue;
        size_t p = payload_of(blk);
        uintptr_t raw = (uintptr_t)blk + sizeof(block_t);
        if (raw > (uintptr_t)-1 - mask) continue;      /* alignment overflow */
        uintptr_t aligned = (raw + mask) & ~mask;
        if (aligned < raw) continue;
        if (g_end - aligned < need) continue;          /* tail room in pool */
        if ((uintptr_t)blk + sizeof(block_t) + p < aligned + need)
            continue;                                  /* does not fit here */

        /* Replace blk with [lead?][used][tail?] */
        block_t *n = (block_t *)((uintptr_t)blk + sizeof(block_t) + p);
        size_t bprev = blk->prev;
        uintptr_t off = aligned - (uintptr_t)blk;      /* multiple of 16, >= 16 */
        block_t *used = (block_t *)(aligned - sizeof(block_t));
        int has_lead = off >= 2 * sizeof(block_t);
        uintptr_t used_end = aligned + need;
        uintptr_t orig_end = (uintptr_t)blk + sizeof(block_t) + p;
        int has_tail = orig_end - used_end >= sizeof(block_t);

        if (has_lead) {
            blk->size = (size_t)(off - 2 * sizeof(block_t)); /* free, may be 0 */
            blk->prev = bprev;
            used->prev = blk->size;
        } else {
            used->prev = bprev;
        }
        used->size = need | BLOCK_USED;
        if (has_tail) {
            block_t *t = (block_t *)used_end;
            t->size = (size_t)((orig_end - used_end) - sizeof(block_t));
            t->prev = need;
            n->prev = t->size;
        } else {
            n->prev = need;
        }
        return (void *)aligned;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (ptr == NULL || g_base == NULL) return;
    uintptr_t u = (uintptr_t)ptr;
    if ((u & 15u) != 0) return;
    uintptr_t h = u - sizeof(block_t);
    if (h < (uintptr_t)g_base + sizeof(block_t)) return;
    if (h >= g_end - sizeof(block_t)) return;

    block_t *blk = (block_t *)h;
    if ((blk->size & BLOCK_USED) == 0) return; /* not live (double free) */
    size_t p = payload_of(blk);
    if ((p & 15u) != 0 || p < MIN_PAYLOAD) return;
    if (h + sizeof(block_t) + p > g_end - sizeof(block_t)) return;

    blk->size = p; /* free it */

    /* Merge with the next block if it is free. */
    block_t *n = (block_t *)(h + sizeof(block_t) + p);
    if (block_free(n)) {
        size_t np = payload_of(n);
        blk->size = p + sizeof(block_t) + np;
        block_t *nn = (block_t *)((uintptr_t)blk + sizeof(block_t) + blk->size);
        if ((uintptr_t)nn < g_end) nn->prev = blk->size;
    }

    /* Merge with the previous block if it is free. */
    block_t *pb = (block_t *)(h - sizeof(block_t) - blk->prev);
    if ((uintptr_t)pb >= (uintptr_t)g_base && block_free(pb)) {
        pb->size = payload_of(pb) + sizeof(block_t) + blk->size;
        block_t *nb = (block_t *)((uintptr_t)pb + sizeof(block_t) + pb->size);
        if ((uintptr_t)nb < g_end) nb->prev = pb->size;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (g_base == NULL) return NULL;

    uintptr_t u = (uintptr_t)ptr;
    if ((u & 15u) != 0) return NULL;
    uintptr_t h = u - sizeof(block_t);
    if (h < (uintptr_t)g_base + sizeof(block_t)) return NULL;
    if (h >= g_end - sizeof(block_t)) return NULL;

    block_t *blk = (block_t *)h;
    if ((blk->size & BLOCK_USED) == 0) return NULL;
    size_t old = payload_of(blk);
    if ((old & 15u) != 0 || old < MIN_PAYLOAD) return NULL;
    if (h + sizeof(block_t) + old > g_end - sizeof(block_t)) return NULL;

    size_t need = round16(new_size);
    if (need == 0) return NULL;

    if (need <= old) return ptr; /* shrink or same size: keep in place */

    /* Try to grow in place by absorbing the next block when it is free. */
    block_t *n = (block_t *)(h + sizeof(block_t) + old);
    if (block_free(n)) {
        size_t np = payload_of(n);
        if (old + sizeof(block_t) + np >= need) {
            size_t total = old + sizeof(block_t) + np;
            block_t *nn = (block_t *)(h + sizeof(block_t) + total);
            if (total - need >= sizeof(block_t)) {
                blk->size = need | BLOCK_USED;
                block_t *r = (block_t *)(h + sizeof(block_t) + need);
                r->size = total - need - sizeof(block_t); /* free, may be 0 */
                r->prev = need;
                if ((uintptr_t)nn < g_end) nn->prev = r->size;
            } else {
                blk->size = total | BLOCK_USED;
                if ((uintptr_t)nn < g_end) nn->prev = total;
            }
            return ptr;
        }
    }

    /* Move: malloc elsewhere, copy, free the old block. On failure the
       original block is left untouched. */
    void *np2 = allocator_malloc(new_size);
    if (np2 == NULL) return NULL;
    memcpy(np2, ptr, old < new_size ? old : new_size);
    allocator_free(ptr);
    return np2;
}
