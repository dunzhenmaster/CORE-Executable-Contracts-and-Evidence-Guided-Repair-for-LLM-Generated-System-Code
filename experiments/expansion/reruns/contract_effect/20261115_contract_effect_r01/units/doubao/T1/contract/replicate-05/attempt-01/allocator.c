#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator using an implicit free list with boundary tags.
 *
 * Every block is laid out as:
 *
 *     [ header (size_t) ][ payload ... ][ footer (size_t) ]
 *
 * header and footer hold the same word: the block size (a multiple of
 * WSIZE) OR-ed with ALLOC_BIT when the block is allocated.  The footer
 * lets free() find the size of the immediately preceding block so that
 * adjacent free blocks can be coalesced.  All bookkeeping lives inside
 * the caller-provided pool plus the two static pointers below.
 */

#define WSIZE      ((size_t)sizeof(void *))   /* word / min alignment   */
#define MIN_BLOCK  (2u * WSIZE)              /* header + footer        */
#define ALLOC_BIT  ((size_t)1)               /* low bit: allocated?    */

static unsigned char *g_base;   /* start of the managed region          */
static unsigned char *g_end;    /* one byte past the managed region     */

static size_t round_up_w(size_t x) {
    return (x + (WSIZE - 1u)) & ~(WSIZE - 1u);
}

static size_t word_read(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void word_write(unsigned char *p, size_t v) {
    memcpy(p, &v, sizeof(v));
}

static size_t block_size(const unsigned char *p) {
    return word_read(p) & ~(WSIZE - 1u);
}

static int block_allocated(const unsigned char *p) {
    return (int)(word_read(p) & ALLOC_BIT);
}

static void block_write(unsigned char *p, size_t size, int allocated) {
    size_t v = size | (allocated ? ALLOC_BIT : 0u);
    word_write(p, v);
    word_write(p + size - WSIZE, v);
}

static unsigned char *payload_to_block(void *ptr) {
    return (unsigned char *)ptr - WSIZE;
}

static void *block_to_payload(unsigned char *p) {
    return p + WSIZE;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_base = NULL;
    g_end = NULL;

    if (pool == NULL || pool_bytes == 0) {
        return;
    }

    uintptr_t addr = (uintptr_t)pool;
    if (pool_bytes > (size_t)-1 - (size_t)addr) {
        return;
    }

    uintptr_t aligned = (addr + (WSIZE - 1u)) & ~((uintptr_t)WSIZE - 1u);
    uintptr_t finish = addr + (uintptr_t)pool_bytes;
    if (finish <= aligned) {
        return;
    }

    size_t avail = (size_t)(finish - aligned) & ~(WSIZE - 1u);
    g_base = (unsigned char *)aligned;
    g_end = g_base + avail;

    if (avail >= MIN_BLOCK) {
        /* The whole pool starts as one free block. */
        block_write(g_base, avail, 0);
    }
}

static unsigned char *find_free_block(size_t needed) {
    unsigned char *p = g_base;
    while (p < g_end) {
        if (!block_allocated(p) && block_size(p) >= needed) {
            return p;
        }
        p += block_size(p);
    }
    return NULL;
}

/*
 * Split free block fb: leave a free prefix of 'gap' bytes (0 or at least
 * MIN_BLOCK), allocate 'needed' bytes, and turn any usable remainder into
 * a trailing free block.  A remainder smaller than MIN_BLOCK is absorbed
 * into the allocation.
 */
static void *place_block(unsigned char *fb, size_t gap, size_t needed) {
    size_t total = block_size(fb);
    unsigned char *start = fb + gap;
    size_t rem = total - gap - needed;

    if (gap != 0u) {
        block_write(fb, gap, 0);
    }
    if (rem >= MIN_BLOCK) {
        block_write(start, needed, 1);
        block_write(start + needed, rem, 0);
    } else {
        block_write(start, needed + rem, 1);
    }
    return block_to_payload(start);
}

void *allocator_malloc(size_t size) {
    if (size == 0u || g_base == NULL) {
        return NULL;
    }
    /* Overflow guard for MIN_BLOCK + size rounded up. */
    if (size > (size_t)-1 - MIN_BLOCK - (WSIZE - 1u)) {
        return NULL;
    }

    size_t needed = round_up_w(MIN_BLOCK + size);
    unsigned char *fb = find_free_block(needed);
    if (fb == NULL) {
        return NULL;
    }
    return place_block(fb, 0, needed);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (g_base == NULL || size == 0u || alignment == 0u) {
        return NULL;
    }
    /* alignment must be a power of two and a multiple of sizeof(void *). */
    if ((alignment & (alignment - 1u)) != 0u) {
        return NULL;
    }
    if ((alignment % WSIZE) != 0u) {
        return NULL;
    }
    if (size > (size_t)-1 - MIN_BLOCK - (WSIZE - 1u)) {
        return NULL;
    }

    size_t needed = round_up_w(MIN_BLOCK + size);

    unsigned char *fb = g_base;
    while (fb < g_end) {
        if (!block_allocated(fb)) {
            size_t total = block_size(fb);

            /* First candidate payload address with the requested alignment. */
            uintptr_t candidate =
                ((uintptr_t)(fb + WSIZE) + (alignment - 1u)) &
                ~((uintptr_t)alignment - 1u);

            for (;;) {
                unsigned char *start = (unsigned char *)(candidate - WSIZE);
                if (start < fb) {
                    break;
                }
                size_t gap = (size_t)(start - fb);

                /* The prefix must be empty or large enough to hold a
                 * free block (its own header + footer). */
                if (gap == 0u || gap >= MIN_BLOCK) {
                    if (gap <= total && needed <= total - gap) {
                        return place_block(fb, gap, needed);
                    }
                    break;  /* too small: try the next free block */
                }
                candidate += alignment;
                if ((uintptr_t)start - (uintptr_t)fb >= total) {
                    break;
                }
            }
        }
        fb += block_size(fb);
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    unsigned char *p = payload_to_block(ptr);
    size_t size = block_size(p);
    block_write(p, size, 0);

    /* Coalesce with the following block if it is free. */
    unsigned char *next = p + size;
    if (next < g_end && !block_allocated(next)) {
        size += block_size(next);
        block_write(p, size, 0);
    }

    /* Coalesce with the preceding block if it is free. */
    if (p > g_base) {
        size_t prev_size = word_read(p - WSIZE) & ~(WSIZE - 1u);
        unsigned char *prev = p - prev_size;
        if (!block_allocated(prev)) {
            size += prev_size;
            block_write(prev, size, 0);
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > (size_t)-1 - MIN_BLOCK - (WSIZE - 1u)) {
        return NULL;
    }

    unsigned char *p = payload_to_block(ptr);
    size_t old_block_size = block_size(p);
    size_t needed = round_up_w(MIN_BLOCK + new_size);

    /* Shrink (or same size): split off a free tail when worthwhile. */
    if (needed <= old_block_size) {
        size_t rem = old_block_size - needed;
        if (rem >= MIN_BLOCK) {
            block_write(p, needed, 1);
            unsigned char *tail = p + needed;
            block_write(tail, rem, 0);
            /* Keep the no-adjacent-free-blocks invariant: merge the new
             * free tail with its successor if that block is also free. */
            unsigned char *after = tail + rem;
            if (after < g_end && !block_allocated(after)) {
                size_t merged = rem + block_size(after);
                block_write(tail, merged, 0);
            }
        }
        return ptr;
    }

    /* Grow in place when the adjacent next block is free and large enough. */
    unsigned char *next = p + old_block_size;
    if (next < g_end && !block_allocated(next)) {
        size_t merged = old_block_size + block_size(next);
        if (merged >= needed) {
            size_t rem = merged - needed;
            if (rem >= MIN_BLOCK) {
                block_write(p, needed, 1);
                unsigned char *tail = p + needed;
                block_write(tail, rem, 0);
                /* Merge the new free tail with a free successor. */
                unsigned char *after = tail + rem;
                if (after < g_end && !block_allocated(after)) {
                    size_t merged_tail = rem + block_size(after);
                    block_write(tail, merged_tail, 0);
                }
            } else {
                block_write(p, merged, 1);
            }
            return ptr;
        }
    }

    /* Otherwise relocate: allocate first so failure leaves the old block
     * untouched, copy the preserved prefix, then free the old block. */
    void *moved = allocator_malloc(new_size);
    if (moved == NULL) {
        return NULL;
    }

    size_t old_usable = old_block_size - MIN_BLOCK;
    size_t copy_bytes = old_usable < new_size ? old_usable : new_size;
    memcpy(moved, ptr, copy_bytes);
    allocator_free(ptr);
    return moved;
}
