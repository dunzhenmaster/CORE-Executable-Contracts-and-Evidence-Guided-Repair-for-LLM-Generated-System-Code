/*
 * allocator.c - fixed-pool memory allocator.
 *
 * Design: implicit block list inside the caller-provided pool with
 * boundary tags (header + footer), plus a doubly-linked explicit free
 * list whose prev/next pointers live in the payload area of free
 * blocks.  First-fit placement, immediate coalescing on free, in-place
 * shrink/expand for realloc.  All blocks are multiples of 16 bytes with
 * a 16-byte header, so every payload is at least 16-byte aligned;
 * larger alignments are satisfied by splitting the head of an
 * over-sized block.  No calls to the system allocator.
 *
 * Invariants:
 *  - A block header occupies 16 bytes: {size, pad}.  The `size` field
 *    is the whole block size in bytes (header + payload + footer) with
 *    bit 0 doubling as the "free" flag.  All block sizes are multiples
 *    of 16, so bit 0 is otherwise unused.
 *  - Each block stores its size in a footer of sizeof(size_t) bytes at
 *    the very end of the block.  The footer MUST hold the flag-free
 *    size: it is the only way to walk from a block back to its
 *    predecessor, and a footer value carrying the flag bit would make
 *    that walk land one byte before the real header (corrupting the
 *    implicit list and, on free, dereferencing garbage).
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define HDR_SIZE  16                     /* block header size            */
#define FTR_SIZE  ((unsigned)sizeof(size_t))
#define MIN_BLOCK 48                     /* hdr + 2 ptrs + ftr, rounded  */
#define FREE_BIT  ((size_t)1)

typedef struct block {
    size_t size;   /* total block bytes (hdr+payload+ftr); bit0 = free */
    size_t pad;    /* keeps header 16 bytes -> payloads 16-aligned     */
} block_t;

static unsigned char *pool_base;   /* first block (16-byte aligned)   */
static uintptr_t      pool_end;    /* one past last usable byte       */
static block_t       *free_head;   /* explicit free list, unsorted    */

static size_t round_up16(size_t n) {
    return (n + 15) & ~(size_t)15;
}

static size_t bsize(block_t *b) { return b->size & ~FREE_BIT; }
static int    bisfree(block_t *b) { return (b->size & FREE_BIT) != 0; }

/* Store the flag-free size: the footer is read back as the distance
   from the end of a block to its header, so the flag bit must not be
   part of it. */
static void set_footer(block_t *b) {
    *(size_t *)((char *)b + bsize(b) - FTR_SIZE) = bsize(b);
}

/* Free-list links live in the payload area of free blocks. */
static block_t **fl_prev(block_t *b) {
    return (block_t **)((char *)b + HDR_SIZE);
}
static block_t **fl_next(block_t *b) {
    return (block_t **)((char *)b + HDR_SIZE + sizeof(block_t *));
}

static void fl_remove(block_t *b) {
    block_t *p = *fl_prev(b);
    block_t *n = *fl_next(b);
    if (p) *fl_next(p) = n; else free_head = n;
    if (n) *fl_prev(n) = p;
}

static void fl_insert(block_t *b) {
    *fl_prev(b) = NULL;
    *fl_next(b) = free_head;
    if (free_head) *fl_prev(free_head) = b;
    free_head = b;
}

void allocator_init(void *pool, size_t pool_bytes) {
    free_head = NULL;
    pool_base = NULL;
    pool_end  = 0;

    if (!pool) return;
    if ((uintptr_t)pool > UINTPTR_MAX - pool_bytes) return;

    uintptr_t start = ((uintptr_t)pool + 15) & ~(uintptr_t)15;
    uintptr_t end   = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)15;

    if (end <= start || end - start < MIN_BLOCK) return;

    pool_base = (unsigned char *)start;
    pool_end  = end;

    block_t *b = (block_t *)start;
    b->size = (size_t)(end - start) | FREE_BIT;
    set_footer(b);
    fl_insert(b);
}

static block_t *find_fit(size_t total) {
    for (block_t *b = free_head; b; b = *fl_next(b)) {
        if (bsize(b) >= total) return b;
    }
    return NULL;
}

/* Carve a block of exactly `total` bytes out of free block b. */
static void place(block_t *b, size_t total) {
    size_t rem = bsize(b) - total;
    fl_remove(b);
    if (rem >= MIN_BLOCK) {
        block_t *nb = (block_t *)((char *)b + total);
        nb->size = rem | FREE_BIT;
        set_footer(nb);
        fl_insert(nb);
        b->size = total;
    } else {
        b->size = bsize(b);          /* keep whole block, clear free bit */
    }
    set_footer(b);
}

void *allocator_malloc(size_t size) {
    if (size == 0) return NULL;
    if (!pool_base) return NULL;
    if (size > SIZE_MAX - HDR_SIZE - FTR_SIZE - 15) return NULL;

    size_t total = round_up16(size + HDR_SIZE + FTR_SIZE);
    if (total < MIN_BLOCK) total = MIN_BLOCK;
    if (total > (size_t)(pool_end - (uintptr_t)pool_base)) return NULL;

    block_t *b = find_fit(total);
    if (!b) return NULL;
    place(b, total);
    return (char *)b + HDR_SIZE;
}

/* Internal free: coalesce with physical neighbours, then list-insert. */
static void free_block(block_t *b) {
    block_t *next = (block_t *)((char *)b + bsize(b));
    if ((char *)next < (char *)pool_end && bisfree(next)) {
        fl_remove(next);
        b->size = bsize(b) + bsize(next);
    }
    if ((char *)b > (char *)pool_base) {
        size_t psize = *(size_t *)((char *)b - FTR_SIZE) & ~FREE_BIT;
        block_t *prev = (block_t *)((char *)b - psize);
        if (bisfree(prev)) {
            fl_remove(prev);
            prev->size = psize + bsize(b);
            b = prev;
        }
    }
    b->size |= FREE_BIT;
    set_footer(b);
    fl_insert(b);
}

void allocator_free(void *ptr) {
    if (!ptr) return;
    block_t *b = (block_t *)((char *)ptr - HDR_SIZE);
    if (bisfree(b)) return;          /* not a live block: double free   */
    free_block(b);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    /* alignment must be a power of two and a multiple of sizeof(void*). */
    if (size == 0 || alignment == 0) return NULL;
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (alignment % sizeof(void *) != 0) return NULL;

    /* Any alignment <= 16 is implied by the 16-byte payload alignment. */
    if (alignment <= HDR_SIZE) return allocator_malloc(size);
    if (!pool_base) return NULL;
    if (alignment > SIZE_MAX - MIN_BLOCK) return NULL;
    if (size > SIZE_MAX - alignment - MIN_BLOCK) return NULL;

    /* Over-allocate so a head-split can produce an aligned payload while
       leaving both halves at least MIN_BLOCK bytes.  The adjustment is
       at most `alignment` (payloads are 16-byte aligned and the split
       tail is padded up by MIN_BLOCK when too small). */
    void *raw = allocator_malloc(size + alignment + MIN_BLOCK);
    if (!raw) return NULL;

    uintptr_t p = (uintptr_t)raw;
    uintptr_t q = (p + alignment - 1) & ~(uintptr_t)(alignment - 1);
    /* When the payload is already aligned there is nothing to split.
       Otherwise make sure the head remainder is either zero-sized (not
       split) or at least MIN_BLOCK bytes, so every block we ever create
       can hold the free-list links and a footer. */
    if (q != p && q - p < MIN_BLOCK) q += alignment;

    if (q != p) {
        block_t *b     = (block_t *)((char *)p - HDR_SIZE);
        size_t   total = bsize(b);
        size_t   diff  = (size_t)(q - p);   /* multiple of 16, >= MIN_BLOCK */
        block_t *nb    = (block_t *)((char *)q - HDR_SIZE);

        /* Set up the allocated tail block first (free_block inspects it). */
        nb->size = total - diff;
        set_footer(nb);
        /* Turn the head remainder into a properly coalesced free block. */
        b->size = diff;
        set_footer(b);
        free_block(b);
    }
    return (void *)q;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!pool_base) return NULL;
    if (new_size > SIZE_MAX - HDR_SIZE - FTR_SIZE - 15) return NULL;

    block_t *b = (block_t *)((char *)ptr - HDR_SIZE);
    size_t old_total = bsize(b);
    size_t new_total = round_up16(new_size + HDR_SIZE + FTR_SIZE);
    if (new_total < MIN_BLOCK) new_total = MIN_BLOCK;

    /* Shrink in place, splitting off a free tail when worthwhile. */
    if (new_total <= old_total) {
        size_t rem = old_total - new_total;
        if (rem >= MIN_BLOCK) {
            b->size = new_total;
            set_footer(b);
            block_t *nb = (block_t *)((char *)b + new_total);
            nb->size = rem;
            free_block(nb);
        }
        return ptr;
    }

    /* Try to grow by absorbing a free physical successor. */
    block_t *next = (block_t *)((char *)b + old_total);
    if ((char *)next < (char *)pool_end && bisfree(next) &&
        old_total + bsize(next) >= new_total) {
        fl_remove(next);
        b->size = old_total + bsize(next);
        size_t rem = bsize(b) - new_total;
        if (rem >= MIN_BLOCK) {
            b->size = new_total;
            set_footer(b);
            block_t *nb = (block_t *)((char *)b + new_total);
            nb->size = rem;
            free_block(nb);
        } else {
            set_footer(b);
        }
        return ptr;
    }

    /* Otherwise allocate, copy, and release. */
    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    size_t copy = old_total - HDR_SIZE - FTR_SIZE;
    if (copy > new_size) copy = new_size;
    memcpy(np, ptr, copy);
    free_block(b);
    return np;
}
