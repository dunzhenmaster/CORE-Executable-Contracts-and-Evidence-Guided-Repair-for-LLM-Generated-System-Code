/*
 * allocator.c - fixed-pool allocator implementing contract.md.
 *
 * Free space is an address-ordered, intrusive doubly linked list of free
 * spans.  A span occupies [s, s + sizeof(span_t) + s->size): the node is the
 * first sizeof(span_t) bytes, the remainder is usable.
 *
 * Each live allocation reserves a "region" [hdr, reg):
 *   hdr = span node position at allocation time,
 *   reg = align_up(base + size, sizeof(void*)).
 * The user pointer is base = align_up(hdr + sizeof(span_t), alignment).
 * Carving regions out of disjoint free spans keeps every live usable range
 * [base, base+size) inside its own region, so live blocks never overlap.
 *
 * The live-block table is a fixed static array owned by this module; it
 * records {base, size, hdr} for every live allocation.  free()/realloc()
 * accept a pointer only on an exact live-table match, so bogus pointers,
 * interior pointers and double frees are no-ops, and no in-pool markers are
 * needed that user writes could corrupt.
 *
 * No system allocator calls, no threads, no signals, no atomics.
 */
#include "allocator.h"

#include <stdint.h>

#define POOL_CAP_MAX ((size_t)1 << 30) /* largest accepted pool: 1 GiB  */
#define BLOCK_MAX    ((size_t)1 << 22) /* fixed live-block table size   */

typedef struct span {
    struct span *prev; /* address-order neighbour, NULL at pool start      */
    struct span *next; /* address-order neighbour, NULL at pool end        */
    size_t       size; /* usable bytes in [s + sizeof(span_t), region end) */
} span_t;

typedef struct block {
    void  *base; /* pointer handed to the user                            */
    size_t size; /* exact requested size                                  */
    void  *hdr;  /* region start (span node position at allocation time)  */
} block_t;

static span_t *free_head = NULL;
static block_t block_table[BLOCK_MAX];
static size_t  block_count = 0;

static uintptr_t align_up(uintptr_t v, uintptr_t a) {
    return (v + a - 1) & ~(a - 1);
}

/* Consume the first `region` bytes of span s's region, keeping the list
 * address-ordered.  Caller guarantees sizeof(span_t) + 8 <= region <=
 * sizeof(span_t) + s->size. */
static void span_take(span_t *s, size_t region) {
    span_t *rest;
    if (sizeof(span_t) + s->size > region) {
        rest = (span_t *)((unsigned char *)s + region);
        rest->prev = s->prev;
        rest->next = s->next;
        rest->size = s->size - (region - sizeof(span_t));
        if (rest->prev != NULL) {
            rest->prev->next = rest;
        } else {
            free_head = rest;
        }
        if (rest->next != NULL) {
            rest->next->prev = rest;
        }
    } else {
        if (s->prev != NULL) {
            s->prev->next = s->next;
        } else {
            free_head = s->next;
        }
        if (s->next != NULL) {
            s->next->prev = s->prev;
        }
    }
}

/* Exact lookup of a live block by user pointer; -1 if unknown. */
static long block_find(const void *ptr) {
    size_t i;
    for (i = 0; i < block_count; i++) {
        if (block_table[i].base == ptr) {
            return (long)i;
        }
    }
    return -1;
}

static void block_remove(size_t i) {
    block_count--;
    block_table[i] = block_table[block_count];
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start = (uintptr_t)pool;
    uintptr_t stop;

    block_count = 0;
    free_head = NULL;

    if (pool == NULL || pool_bytes > POOL_CAP_MAX) {
        return;
    }
    stop = (start + pool_bytes) & ~((uintptr_t)sizeof(void *) - 1);
    start = align_up(start, sizeof(void *));
    if (stop <= start || stop - start < sizeof(span_t) + sizeof(void *)) {
        return; /* too small to hold a usable span: every alloc returns NULL */
    }
    free_head = (span_t *)start;
    free_head->prev = NULL;
    free_head->next = NULL;
    free_head->size = (size_t)(stop - start) - sizeof(span_t);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    span_t *s;

    if (size == 0) {
        return NULL;
    }
    /* alignment must be a power of two AND a multiple of sizeof(void*). */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0 ||
        (alignment % sizeof(void *)) != 0) {
        return NULL;
    }
    if (size > POOL_CAP_MAX || block_count >= BLOCK_MAX) {
        return NULL;
    }
    for (s = free_head; s != NULL; s = s->next) {
        unsigned char *hdr = (unsigned char *)s;
        uintptr_t lo = (uintptr_t)hdr + sizeof(span_t);
        uintptr_t base = align_up(lo, (uintptr_t)alignment);
        uintptr_t end = base + (uintptr_t)size;
        uintptr_t reg = align_up(end, sizeof(void *));
        uintptr_t rend = (uintptr_t)hdr + sizeof(span_t) + s->size;
        if (reg > rend) {
            continue; /* first fit: keep searching; nothing is mutated */
        }
        span_take(s, (size_t)(reg - (uintptr_t)hdr));
        block_table[block_count].base = (void *)base;
        block_table[block_count].size = size;
        block_table[block_count].hdr = (void *)hdr;
        block_count++;
        return (void *)base;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return allocator_aligned_alloc(sizeof(void *), size);
}

void allocator_free(void *ptr) {
    long idx;
    size_t size;
    uintptr_t hdr;
    uintptr_t reg;
    span_t *s;
    span_t *prev;
    span_t *next;

    if (ptr == NULL) {
        return; /* free(NULL) is a no-op */
    }
    idx = block_find(ptr);
    if (idx < 0) {
        return; /* unknown or already-freed pointer: no-op */
    }
    hdr = (uintptr_t)block_table[idx].hdr;
    size = block_table[idx].size;
    block_remove((size_t)idx);

    reg = align_up((uintptr_t)ptr + size, sizeof(void *));
    s = (span_t *)hdr;
    s->size = (reg - hdr) - sizeof(span_t);

    /* Address-ordered insertion with coalescing on both sides. */
    prev = NULL;
    next = free_head;
    while (next != NULL && (uintptr_t)next < hdr) {
        prev = next;
        next = next->next;
    }
    if (prev != NULL &&
        (uintptr_t)prev + sizeof(span_t) + prev->size == hdr) {
        /* Left neighbour touches: absorb this region into it. */
        prev->size = (reg - (uintptr_t)prev) - sizeof(span_t);
        s = prev;
    } else {
        s->prev = prev;
        s->next = next;
        if (prev != NULL) {
            prev->next = s;
        } else {
            free_head = s;
        }
        if (next != NULL) {
            next->prev = s;
        }
    }
    if (next != NULL &&
        (uintptr_t)s + sizeof(span_t) + s->size == (uintptr_t)next) {
        /* Right neighbour touches: absorb it. */
        s->size = ((uintptr_t)next + sizeof(span_t) + next->size -
                   (uintptr_t)s) -
                  sizeof(span_t);
        s->next = next->next;
        if (s->next != NULL) {
            s->next->prev = s;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    long idx;
    size_t old_size;
    size_t keep;
    size_t j;
    unsigned char *dst;
    const unsigned char *src;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    idx = block_find(ptr);
    if (idx < 0) {
        return NULL; /* unknown pointer: leave everything untouched */
    }
    old_size = block_table[idx].size;
    if (new_size == old_size) {
        return ptr;
    }
    /* Allocate the replacement first: if this fails, the original block is
     * still live and completely unchanged. */
    dst = (unsigned char *)allocator_malloc(new_size);
    if (dst == NULL) {
        return NULL;
    }
    src = (const unsigned char *)ptr;
    keep = old_size < new_size ? old_size : new_size;
    for (j = 0; j < keep; j++) {
        dst[j] = src[j];
    }
    allocator_free(ptr);
    return dst;
}
