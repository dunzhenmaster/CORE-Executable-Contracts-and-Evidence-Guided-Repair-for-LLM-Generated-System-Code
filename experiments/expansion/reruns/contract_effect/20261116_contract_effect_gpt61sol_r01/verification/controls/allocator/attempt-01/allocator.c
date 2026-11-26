/* allocator.c - fixed-pool allocator.
 *
 * Design: every block (live or free) carries a header and all blocks are
 * kept in one doubly-linked list sorted by address, so the list neighbours
 * are also the physical neighbours. Freeing merges with both neighbours;
 * allocation is first-fit with tail splitting. Alignment beyond the
 * baseline is achieved by leaving a small free pad block in front of the
 * payload. All bookkeeping lives inside the pool plus three fixed statics.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_MIN 16u /* every payload is at least this aligned */
#define BLOCK_MAGIC 0xA110CA7Eu

typedef struct block {
    size_t size;        /* usable bytes after the header, multiple of ALIGN_MIN */
    struct block *prev; /* physically lower neighbour, NULL at pool start */
    struct block *next; /* physically higher neighbour, NULL at pool end */
    unsigned int magic;
    unsigned int free;
} block_t;

#define HDR (((sizeof(block_t)) + (size_t)(ALIGN_MIN - 1)) & ~(size_t)(ALIGN_MIN - 1))

static block_t *g_head;     /* first block; list is in address order */
static unsigned char *g_lo; /* first header position inside the pool */
static unsigned char *g_hi; /* one past the last usable pool byte */

static size_t round_up(size_t x, size_t a) {
    return (x + a - 1) & ~(a - 1);
}

/* Return the header of a live block iff ptr looks like a pointer we
 * handed out; otherwise NULL (double free, stale or foreign pointer). */
static block_t *header_of(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;

    if (!g_lo || p < g_lo + HDR || p >= g_hi) return NULL;
    if (((uintptr_t)p & (ALIGN_MIN - 1)) != 0) return NULL;

    block_t *b = (block_t *)(p - HDR);
    if (b->magic != BLOCK_MAGIC || b->free != 0) return NULL;
    if (b->size > (size_t)(g_hi - p)) return NULL;
    return b;
}

/* Merge b with its physically next block when that one is free. */
static void merge_next(block_t *b) {
    block_t *n = b->next;

    if (n && n->free) {
        b->size += HDR + n->size;
        b->next = n->next;
        if (b->next) b->next->prev = b;
    }
}

/* Carve a free block b: optional d-byte front pad (stays free, d is a
 * multiple of ALIGN_MIN and at least HDR + ALIGN_MIN), then the block to
 * hand out sized `need`, then an optional free tail remainder. */
static void carve(block_t *b, size_t d, size_t need) {
    uintptr_t base = (uintptr_t)b;
    size_t span = b->size;
    block_t *after = b->next;

    if (d > 0) {
        block_t *pad = b;

        pad->size = d - HDR;
        b = (block_t *)(base + d);
        b->size = span - d;
        b->magic = BLOCK_MAGIC;
        b->free = 1;
        b->prev = pad;
        b->next = after;
        if (after) after->prev = b;
        pad->next = b;
    }

    if (b->size >= need + HDR + ALIGN_MIN) {
        block_t *tail = (block_t *)((uintptr_t)b + HDR + need);

        tail->size = b->size - HDR - need;
        tail->magic = BLOCK_MAGIC;
        tail->free = 1;
        tail->prev = b;
        tail->next = b->next;
        if (tail->next) tail->next->prev = tail;
        b->next = tail;
        b->size = need;
    }

    b->free = 0;
    b->magic = BLOCK_MAGIC;
}

/* First-fit scan. For align > ALIGN_MIN the payload start may be unaligned
 * relative to the block, so try front-pad offsets that fix the alignment;
 * each candidate keeps every header ALIGN_MIN-aligned. */
static void *scan_and_carve(size_t need, size_t align) {
    for (block_t *b = g_head; b; b = b->next) {
        if (!b->free || b->size < need) continue;

        uintptr_t payload = (uintptr_t)b + HDR;
        size_t d = 0;

        if (align > ALIGN_MIN) {
            d = (align - (size_t)(payload % align)) % align;
            while (d != 0 && d < HDR + ALIGN_MIN) d += align; /* pad needs a header */
            if (d != 0 && d + need > b->size) continue;
        }

        carve(b, d, need);
        return (void *)(payload + d);
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_head = NULL;
    g_lo = NULL;
    g_hi = NULL;

    if (!pool) return;

    uintptr_t start = round_up((uintptr_t)pool, ALIGN_MIN);
    uintptr_t end = (uintptr_t)pool + pool_bytes;

    end &= ~(uintptr_t)(ALIGN_MIN - 1);
    if (end < start || end - start < HDR + ALIGN_MIN) return;

    block_t *b = (block_t *)start;
    b->size = (size_t)(end - start) - HDR;
    b->prev = NULL;
    b->next = NULL;
    b->magic = BLOCK_MAGIC;
    b->free = 1;

    g_head = b;
    g_lo = (unsigned char *)start;
    g_hi = (unsigned char *)end;
}

void *allocator_malloc(size_t size) {
    if (size == 0 || !g_head) return NULL;
    if (size > (size_t)(g_hi - g_lo)) return NULL;
    return scan_and_carve(round_up(size, ALIGN_MIN), ALIGN_MIN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || !g_head) return NULL;
    if (alignment < sizeof(void *)) return NULL;
    if (alignment & (alignment - 1)) return NULL; /* not a power of two */
    if (alignment % sizeof(void *)) return NULL;
    if (size > (size_t)(g_hi - g_lo)) return NULL;
    return scan_and_carve(round_up(size, ALIGN_MIN), alignment);
}

void allocator_free(void *ptr) {
    if (!ptr) return;

    block_t *b = header_of(ptr);
    if (!b) return;

    b->free = 1;
    merge_next(b);

    block_t *p = b->prev;
    if (p && p->free) {
        p->size += HDR + b->size;
        p->next = b->next;
        if (p->next) p->next->prev = p;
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

    size_t old = b->size;

    if (new_size <= old) {
        size_t shrunk = round_up(new_size, ALIGN_MIN);

        if (old - shrunk >= HDR + ALIGN_MIN) {
            block_t *tail = (block_t *)((uintptr_t)b + HDR + shrunk);

            tail->size = old - HDR - shrunk;
            tail->magic = BLOCK_MAGIC;
            tail->free = 1;
            tail->prev = b;
            tail->next = b->next;
            if (tail->next) tail->next->prev = tail;
            b->next = tail;
            b->size = shrunk;
            merge_next(tail);
        }
        return ptr;
    }

    /* Grow in place by absorbing a free physical neighbour. */
    if (b->next && b->next->free && old + HDR + b->next->size >= new_size) {
        merge_next(b);

        size_t shrunk = round_up(new_size, ALIGN_MIN);
        if (b->size - shrunk >= HDR + ALIGN_MIN) {
            block_t *tail = (block_t *)((uintptr_t)b + HDR + shrunk);

            tail->size = b->size - HDR - shrunk;
            tail->magic = BLOCK_MAGIC;
            tail->free = 1;
            tail->prev = b;
            tail->next = b->next;
            if (tail->next) tail->next->prev = tail;
            b->next = tail;
            b->size = shrunk;
            merge_next(tail);
        }
        return ptr;
    }

    void *n = allocator_malloc(new_size);
    if (!n) return NULL; /* original block stays valid */

    memcpy(n, ptr, old < new_size ? old : new_size);
    allocator_free(ptr);
    return n;
}
