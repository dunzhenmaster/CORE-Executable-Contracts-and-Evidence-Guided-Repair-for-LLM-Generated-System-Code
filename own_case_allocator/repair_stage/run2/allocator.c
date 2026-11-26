#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * First-fit free-list allocator over a caller-provided pool.
 *
 * Every block starts with a two-word header:
 *   [ size (payload bytes, low bit = allocated tag) | raw (same, untagged) ]
 * Blocks are physically contiguous, so the pool can always be walked from
 * the start. Free blocks are linked in a singly linked free list threaded
 * through the first pointer-sized word of their payload.
 *
 * Aligned allocations: a free block's payload is always sizeof(size_t)-
 * aligned. For larger alignments we advance the user pointer to the next
 * alignment boundary and place a "fake" header right before it (in the
 * padding). The real header at the block start is marked allocated with a
 * raw size that makes the physical walk land exactly on the fake header,
 * so free(ptr) / realloc(ptr) work through the fake header like any other
 * block. The padding words are internal waste, bounded by the alignment.
 */

typedef struct block_header {
    size_t size; /* payload bytes; low bit set = allocated */
    size_t raw;  /* same size, untagged; used for physical walking */
} block_header;

#define ALLOC_TAG ((size_t)1)
#define PAD_TAG ((size_t)2) /* set on an aligned allocation's padding head */
#define HDR_BYTES (sizeof(block_header))
#define MIN_BLOCK (sizeof(void *)) /* smallest free-block payload */

static block_header *g_start; /* first block */
static block_header *g_end;   /* one past the last pool byte */
static void **g_free_head;

static size_t align_up(size_t n, size_t a) {
    return (n + a - 1) & ~(a - 1);
}

static int is_allocated(const block_header *h) {
    return (h->size & ALLOC_TAG) != 0;
}

static size_t payload_size(const block_header *h) {
    return h->size & ~ALLOC_TAG;
}

static block_header *next_block(block_header *h) {
    char *p = (char *)h + HDR_BYTES + h->raw;
    if (p >= (char *)g_end) return NULL;
    return (block_header *)p;
}

static void *payload_of(block_header *h) {
    return (char *)h + HDR_BYTES;
}

static block_header *header_of(void *payload) {
    return (block_header *)((char *)payload - HDR_BYTES);
}

static void fl_set_next(void **node, void **next) {
    node[0] = (void *)next;
}

static void **fl_next(void **node) {
    return (void **)node[0];
}

static void fl_insert(void **node) {
    fl_set_next(node, g_free_head);
    g_free_head = node;
}

static void fl_remove(void **node) {
    void **prev = NULL;
    void **cur = g_free_head;
    while (cur) {
        if (cur == node) {
            if (prev)
                fl_set_next(prev, fl_next(cur));
            else
                g_free_head = fl_next(cur);
            return;
        }
        prev = cur;
        cur = fl_next(cur);
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    /* Reset all state up front so that a failed/empty init leaves the
     * allocator inert (every request returns NULL) rather than half-set-up. */
    g_start = NULL;
    g_end = NULL;
    g_free_head = NULL;

    if (pool == NULL) return;

    uintptr_t base = (uintptr_t)pool;
    uintptr_t aligned =
        (base + sizeof(size_t) - 1) & ~(uintptr_t)(sizeof(size_t) - 1);
    size_t skew = (size_t)(aligned - base);
    if (skew >= pool_bytes) return;
    pool_bytes -= skew;

    /* Keep the usable span a whole number of size_t words. The low bit of a
     * block's size field is the allocated tag, so a ragged span (not a
     * multiple of sizeof(size_t)) would collide with the tag encoding and
     * shift the whole physical layout by one byte. The trailing
     * < sizeof(size_t) bytes are simply left unused. */
    pool_bytes &= ~(sizeof(size_t) - 1);

    /* Need room for at least one block header plus a free-list node. */
    if (pool_bytes < HDR_BYTES + MIN_BLOCK) return;
    /* The pool must end inside the address space (no pointer wraparound). */
    if (aligned > UINTPTR_MAX - pool_bytes) return;

    g_start = (block_header *)aligned;
    g_end = (block_header *)((char *)aligned + pool_bytes);

    size_t avail = pool_bytes - HDR_BYTES;
    g_start->size = avail;
    g_start->raw = avail;
    g_free_head = (void **)((char *)g_start + HDR_BYTES);
    fl_set_next(g_free_head, NULL);
}

/* Take the whole free block h for a `need`-byte allocation, splitting off
 * a trailing free block when there is room for one. */
static void *take_block(block_header *h, size_t need) {
    fl_remove((void **)payload_of(h));
    size_t have = payload_size(h);
    if (have >= need + HDR_BYTES + MIN_BLOCK) {
        size_t rest = have - need - HDR_BYTES;
        block_header *nb = (block_header *)((char *)h + HDR_BYTES + need);
        nb->size = rest;
        nb->raw = rest;
        fl_insert((void **)((char *)nb + HDR_BYTES));
        h->size = need | ALLOC_TAG;
        h->raw = need;
    } else {
        h->size = have | ALLOC_TAG;
        /* h->raw already == have */
    }
    return payload_of(h);
}

void *allocator_malloc(size_t size) {
    /* malloc is aligned_alloc with the minimum supported alignment;
     * size == 0 is rejected there and yields NULL. */
    return allocator_aligned_alloc(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (g_start == NULL) return NULL;

    /* size == 0 is never a satisfiable request. */
    if (size == 0) return NULL;

    /* alignment must be a power of two and a multiple of sizeof(void*).
     * Anything else (0, 1..7, 12, 24, ...) is invalid: reject it instead of
     * silently rounding it up to a legal alignment. */
    if (alignment == 0) return NULL;
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (alignment % sizeof(void *) != 0) return NULL;

    /* Reject sizes whose 8-byte round-up would wrap size_t, and sizes that
     * can never fit inside the pool. The pool bound also keeps the
     * `pad + size` comparisons below free of size_t wraparound, so absurd
     * sizes fail cleanly instead of corrupting the heap. */
    if (size > SIZE_MAX - (sizeof(size_t) - 1)) return NULL;
    size = align_up(size, sizeof(size_t));
    if (size > (size_t)((char *)g_end - (char *)g_start)) return NULL;

    void **cur = g_free_head;
    while (cur != NULL) {
        block_header *h = header_of(cur);
        size_t have = payload_size(h);
        uintptr_t p = (uintptr_t)cur;
        uintptr_t ap = (p + alignment - 1) & ~(uintptr_t)(alignment - 1);
        size_t pad = (size_t)(ap - p);
        if (pad > 0 && pad < HDR_BYTES) {
            pad += alignment; /* padding must fit the fake header */
            ap = p + pad;
        }

        if (pad == 0) {
            if (have >= size) return take_block(h, size);
        } else if (have >= pad + size) {
            /* pad >= HDR_BYTES here: alignment > sizeof(size_t) and both
             * p and ap are multiples of sizeof(size_t). */
            fl_remove(cur);
            h->raw = pad - HDR_BYTES;
            h->size = ((pad - HDR_BYTES) << 1) | ALLOC_TAG | PAD_TAG;

            block_header *fake = (block_header *)ap - 1; /* (ap - HDR) */
            fake->size = size | ALLOC_TAG;
            fake->raw = size;

            size_t tail = have - pad - size; /* bytes after user payload */
            if (tail >= HDR_BYTES + MIN_BLOCK) {
                block_header *rb = (block_header *)((char *)ap + size);
                rb->raw = tail - HDR_BYTES;
                rb->size = rb->raw;
                fl_insert((void **)((char *)rb + HDR_BYTES));
            } else {
                fake->raw = size + tail; /* absorb tiny remainder */
                fake->size = fake->raw | ALLOC_TAG;
            }
            return (void *)ap;
        }
        cur = fl_next(cur);
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (ptr == NULL || g_start == NULL) return;
    block_header *h = header_of(ptr);
    if ((char *)h < (char *)g_start || (char *)h >= (char *)g_end) return;
    if (!is_allocated(h)) return;

    size_t sz = payload_size(h);
    h->size = sz; /* clear tag; h->raw unchanged */
    fl_insert((void **)ptr);

    /* coalesce with the physical next block */
    block_header *nx = next_block(h);
    if (nx != NULL && !is_allocated(nx)) {
        fl_remove((void **)((char *)nx + HDR_BYTES));
        h->raw = sz + HDR_BYTES + nx->raw;
        h->size = h->raw;
    }

    /* coalesce with the physical previous block (requires a walk) */
    block_header *prev = NULL;
    for (block_header *it = g_start; it != NULL && it != h; it = next_block(it))
        prev = it;
    if (prev != NULL && is_allocated(prev) && (prev->size & PAD_TAG)) {
        /* prev is the padding head of this aligned allocation: reclaim the
         * padding by turning prev into one normal free block, then keep
         * merging leftward through it */
        fl_remove((void **)ptr);
        prev->raw = prev->raw + HDR_BYTES + h->raw;
        prev->size = prev->raw;
        fl_insert((void **)((char *)prev + HDR_BYTES));
        h = prev;
        prev = NULL;
        for (block_header *it = g_start; it != NULL && it != h; it = next_block(it))
            prev = it;
    }
    if (prev != NULL && !is_allocated(prev)) {
        fl_remove((void **)((char *)prev + HDR_BYTES));
        fl_remove((void **)((char *)h + HDR_BYTES));
        prev->raw = prev->raw + HDR_BYTES + h->raw;
        prev->size = prev->raw;
        fl_insert((void **)((char *)prev + HDR_BYTES));
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    block_header *h = header_of(ptr);
    size_t old = payload_size(h);
    /* A size whose rounding would wrap cannot be satisfied: fail cleanly
     * and leave the original block untouched. */
    if (new_size > SIZE_MAX - (sizeof(size_t) - 1)) return NULL;
    new_size = align_up(new_size, sizeof(size_t));
    if (new_size <= old) return ptr;

    /* extend in place through the physical next block if it is free */
    block_header *nx = next_block(h);
    if (nx != NULL && !is_allocated(nx) &&
        old + HDR_BYTES + nx->raw >= new_size) {
        fl_remove((void **)((char *)nx + HDR_BYTES));
        size_t total = old + HDR_BYTES + nx->raw;
        if (total >= new_size + HDR_BYTES + MIN_BLOCK) {
            size_t rest = total - new_size - HDR_BYTES;
            block_header *nb = (block_header *)((char *)h + HDR_BYTES + new_size);
            nb->raw = rest;
            nb->size = rest;
            fl_insert((void **)((char *)nb + HDR_BYTES));
            h->raw = new_size;
            h->size = new_size | ALLOC_TAG;
        } else {
            h->raw = total;
            h->size = total | ALLOC_TAG;
        }
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (np == NULL) return NULL;
    memcpy(np, ptr, old);
    allocator_free(ptr);
    return np;
}
