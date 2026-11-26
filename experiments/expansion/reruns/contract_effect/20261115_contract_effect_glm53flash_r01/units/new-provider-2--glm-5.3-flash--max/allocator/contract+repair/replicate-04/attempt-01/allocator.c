/*
 * allocator.c — fixed-pool allocator implementing allocator.h.
 *
 * Design
 * ------
 * The pool is carved into blocks.  Every block occupies
 * [hdr, hdr + size) and starts with a header:
 *
 *     struct block { size, prev, next, magic, epoch, used }
 *
 * All blocks (live and free) are kept on one doubly linked list in
 * increasing address order, so free/realloc can merge with both
 * neighbours in O(1) and malloc is a first fit over the list with tail
 * splitting.  aligned_alloc additionally splits the head of a block so
 * the payload can start on the requested boundary, with the block's own
 * header placed immediately below it.
 *
 * free() validates its argument with the header's magic value and the
 * current init epoch; stale, foreign, or double frees are no-ops.
 *
 * All bookkeeping lives in the pool plus a few module statics.  No
 * system allocator, no threads, no signals, no atomics, no filesystem.
 */

#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BLOCK_MAGIC 0xA110C8Du

typedef struct block {
    size_t size;        /* total bytes of this block, header included */
    struct block *prev; /* neighbouring block below in address order */
    struct block *next; /* neighbouring block above in address order */
    unsigned magic;     /* BLOCK_MAGIC while live, 0 while free */
    unsigned epoch;     /* allocator_init generation this block belongs to */
    unsigned used;      /* 1 = live, 0 = free */
} block_t;

#define UNIT ((size_t)sizeof(void *)) /* granularity / base alignment */
#define MIN_PAYLOAD (UNIT)            /* smallest payload worth splitting off */
#define HDR_SIZE (sizeof(block_t))

_Static_assert(HDR_SIZE % UNIT == 0, "header size must keep payloads aligned");

static unsigned char *pool_lo; /* first block start, UNIT-aligned */
static unsigned char *pool_hi; /* one past the last managed byte */
static block_t *blocks;        /* address-ordered list of all blocks */
static unsigned cur_epoch;     /* generation counter, bumped by init */

static size_t round_up(size_t n) { return (n + UNIT - 1) & ~(UNIT - 1); }

static int good_alignment(size_t a) {
    return a != 0 && (a & (a - 1)) == 0 && a % UNIT == 0;
}

static void *body_of(block_t *b) { return (void *)(b + 1); }

/* Place a fresh block at pos covering [pos, pos + size) and link it
 * between prev and next (either may be NULL). */
static block_t *make_block(unsigned char *pos, size_t size, block_t *prev,
                           block_t *next, unsigned used) {
    block_t *b = (block_t *)pos;
    b->size = size;
    b->prev = prev;
    b->next = next;
    if (prev) prev->next = b;
    if (next) next->prev = b;
    b->epoch = cur_epoch;
    b->used = used;
    b->magic = used ? BLOCK_MAGIC : 0;
    return b;
}

/* Carve the tail of b into a free block when the remainder can stand
 * alone.  b->size and want are multiples of UNIT, hence so is rem. */
static void split_tail(block_t *b, size_t want) {
    size_t rem = b->size - want;
    if (rem >= HDR_SIZE + MIN_PAYLOAD) {
        make_block((unsigned char *)b + want, rem, b, b->next, 0);
        b->size = want;
    }
}

/* First fit for an already rounded request. */
static void *take_block(size_t rsize) {
    size_t want = HDR_SIZE + rsize;
    for (block_t *b = blocks; b; b = b->next) {
        if (b->used || b->size < want) continue;
        split_tail(b, want);
        b->used = 1;
        b->magic = BLOCK_MAGIC;
        return body_of(b);
    }
    return NULL;
}

/* Return ptr's header when ptr looks like the body of a block created
 * in the current generation; otherwise NULL. */
static block_t *header_of(void *ptr) {
    if (!ptr || !pool_lo) return NULL;
    unsigned char *h = (unsigned char *)ptr - HDR_SIZE;
    if (h < pool_lo || h > pool_hi - HDR_SIZE) return NULL;
    if ((uintptr_t)h & (UNIT - 1)) return NULL;
    block_t *b = (block_t *)h;
    if (b->magic != BLOCK_MAGIC || b->epoch != cur_epoch || !b->used)
        return NULL;
    return b;
}

void allocator_init(void *pool, size_t pool_bytes) {
    pool_lo = NULL;
    pool_hi = NULL;
    blocks = NULL;
    cur_epoch++;
    if (!pool) return;
    uintptr_t raw = (uintptr_t)pool;
    uintptr_t start = (raw + UNIT - 1) & ~(uintptr_t)(UNIT - 1);
    if (start < raw) return; /* aligning the pool pointer wrapped */
    size_t skip = (size_t)(start - raw);
    if (pool_bytes < skip) return;
    size_t avail = (pool_bytes - skip) & ~(UNIT - 1);
    if (avail < HDR_SIZE + MIN_PAYLOAD) return;
    pool_lo = (unsigned char *)start;
    pool_hi = pool_lo + avail;
    blocks = make_block(pool_lo, avail, NULL, NULL, 0);
}

void *allocator_malloc(size_t size) {
    if (size == 0 || size > SIZE_MAX - (UNIT - 1)) return NULL;
    if (!pool_lo || size > (size_t)(pool_hi - pool_lo)) return NULL;
    return take_block(round_up(size));
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!good_alignment(alignment) || size == 0) return NULL;
    if (!pool_lo || size > (size_t)(pool_hi - pool_lo)) return NULL;
    size_t rsize = round_up(size);
    size_t want = HDR_SIZE + rsize;

    for (block_t *b = blocks; b; b = b->next) {
        if (b->used) continue;
        unsigned char *bstart = (unsigned char *)b;
        unsigned char *bend = bstart + b->size;
        unsigned char *pstart = bstart + HDR_SIZE;
        uintptr_t t =
            ((uintptr_t)pstart + alignment - 1) & ~(uintptr_t)(alignment - 1);
        /* The live block's header goes at t - HDR_SIZE.  When the natural
         * boundary leaves less than a header (plus a minimal front block)
         * of slack, push to the next boundary past a header. */
        if (t != (uintptr_t)pstart &&
            t - (uintptr_t)pstart < HDR_SIZE + MIN_PAYLOAD)
            t = ((uintptr_t)pstart + HDR_SIZE + MIN_PAYLOAD + alignment - 1) &
                ~(uintptr_t)(alignment - 1);
        unsigned char *target = (unsigned char *)t;
        if (target > bend || (size_t)(bend - target) < rsize) continue;

        block_t *u;
        if (target > pstart) {
            /* Head slack becomes its own free block; the live block's
             * header sits at target - HDR_SIZE, body exactly at target. */
            u = make_block(target - HDR_SIZE,
                           (size_t)(bend - target) + HDR_SIZE, b, b->next, 1);
            b->size = (size_t)(target - pstart);
        } else {
            u = b;
            /* The free block's body already sits on the requested
             * boundary; mark it live here, exactly like take_block
             * does, or it still looks free to the next search. */
            u->used = 1;
            u->magic = BLOCK_MAGIC;
        }

        size_t room = u->size;
        if (room >= want && room - want >= HDR_SIZE + MIN_PAYLOAD)
            split_tail(u, want);
        return body_of(u);
    }
    return NULL;
}

void allocator_free(void *ptr) {
    block_t *b = header_of(ptr);
    if (!b) return;
    b->used = 0;
    b->magic = 0;
    if (b->next && !b->next->used &&
        (unsigned char *)b + b->size == (unsigned char *)b->next) {
        block_t *n = b->next;
        n->magic = 0;
        b->size += n->size;
        b->next = n->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && !b->prev->used &&
        (unsigned char *)b->prev + b->prev->size == (unsigned char *)b) {
        block_t *p = b->prev;
        p->size += b->size;
        p->next = b->next;
        if (b->next) b->next->prev = p;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    block_t *b = header_of(ptr);
    if (!b) return NULL;
    if (!pool_lo || new_size > (size_t)(pool_hi - pool_lo)) return NULL;
    size_t rnew = round_up(new_size);
    size_t old_body = b->size - HDR_SIZE;

    if (rnew <= old_body) { /* shrink in place */
        split_tail(b, HDR_SIZE + rnew);
        return ptr;
    }
    size_t need = HDR_SIZE + rnew;
    while (b->size < need && b->next && !b->next->used &&
           (unsigned char *)b + b->size == (unsigned char *)b->next) {
        block_t *n = b->next; /* absorb a free right neighbour */
        n->magic = 0;
        b->size += n->size;
        b->next = n->next;
        if (b->next) b->next->prev = b;
    }
    if (b->size >= need) { /* grew in place */
        split_tail(b, need);
        return ptr;
    }
    void *fresh = take_block(rnew); /* move: allocate, copy, release */
    if (!fresh) return NULL;        /* original block untouched */
    memcpy(fresh, ptr, old_body < new_size ? old_body : new_size);
    allocator_free(ptr);
    return fresh;
}
