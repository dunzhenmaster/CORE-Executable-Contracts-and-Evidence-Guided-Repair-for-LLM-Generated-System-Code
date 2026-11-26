#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Self-contained free-list allocator over a caller-provided pool.
 *
 * The pool is carved into address-ordered, doubly-linked blocks.  Every
 * block carries an in-band header immediately followed by its payload.
 * Free blocks live in the same list; allocation uses first fit with
 * splitting, and frees coalesce with physically adjacent free neighbours.
 * No system allocator, threads, signals, atomics, or filesystem access.
 */

#define ALLOC_ALIGN ((size_t)_Alignof(max_align_t))
#define MIN_PAYLOAD ALLOC_ALIGN

typedef struct alloc_hdr {
    size_t size;                /* usable payload bytes (header excluded) */
    int free;                   /* nonzero when the block is free        */
    struct alloc_hdr *prev;     /* address-ordered list                   */
    struct alloc_hdr *next;
} alloc_hdr_t;

#define HDR_SIZE (((sizeof(alloc_hdr_t) + (ALLOC_ALIGN - 1)) & ~(ALLOC_ALIGN - 1)))

static char *g_pool_lo;         /* first usable byte of the managed pool */
static char *g_pool_hi;         /* one past the last usable byte         */
static alloc_hdr_t *g_head;     /* first block in the list               */
static int g_ready;

static size_t round_up_sz(size_t x, size_t a) {
    if (x > (size_t)-1 - (a - 1)) {
        return (size_t)-1;
    }
    return (x + (a - 1)) & ~(a - 1);
}

static char *align_ptr(char *p, size_t a) {
    return (char *)(((uintptr_t)p + (a - 1)) & ~((uintptr_t)a - 1));
}

static char *hdr_payload(alloc_hdr_t *h) {
    return (char *)h + HDR_SIZE;
}

static void insert_after(alloc_hdr_t *b, alloc_hdr_t *nb) {
    nb->prev = b;
    nb->next = b->next;
    if (b->next) {
        b->next->prev = nb;
    }
    b->next = nb;
}

/* Carve a free tail off b when the remainder can hold a real block. */
static void split_after(alloc_hdr_t *b, size_t keep) {
    if (b->size - keep >= HDR_SIZE + MIN_PAYLOAD) {
        alloc_hdr_t *nb = (alloc_hdr_t *)(hdr_payload(b) + keep);
        nb->size = b->size - keep - HDR_SIZE;
        nb->free = 1;
        insert_after(b, nb);
        b->size = keep;
    }
}

static void *use_block(alloc_hdr_t *b, size_t need) {
    split_after(b, need);
    b->free = 0;
    return hdr_payload(b);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_ready = 0;
    g_head = NULL;
    g_pool_lo = NULL;
    g_pool_hi = NULL;

    if (!pool || pool_bytes < HDR_SIZE + MIN_PAYLOAD) {
        return;
    }

    uintptr_t base = ((uintptr_t)pool + (ALLOC_ALIGN - 1)) &
                     ~((uintptr_t)ALLOC_ALIGN - 1);
    uintptr_t end = ((uintptr_t)pool + pool_bytes) &
                    ~((uintptr_t)ALLOC_ALIGN - 1);
    if (end <= base || end - base < HDR_SIZE + MIN_PAYLOAD) {
        return;
    }

    alloc_hdr_t *h = (alloc_hdr_t *)base;
    h->size = (size_t)(end - base - HDR_SIZE);
    h->free = 1;
    h->prev = NULL;
    h->next = NULL;

    g_pool_lo = (char *)base;
    g_pool_hi = (char *)end;
    g_head = h;
    g_ready = 1;
}

void *allocator_malloc(size_t size) {
    if (!g_ready) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }
    size_t need = round_up_sz(size, ALLOC_ALIGN);
    if (need == (size_t)-1) {
        return NULL;
    }

    for (alloc_hdr_t *b = g_head; b != NULL; b = b->next) {
        if (b->free && b->size >= need) {
            return use_block(b, need);
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_ready) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL;
    }
    if (alignment < ALLOC_ALIGN) {
        alignment = ALLOC_ALIGN;
    }
    if (size == 0) {
        size = 1;
    }
    size_t need = round_up_sz(size, ALLOC_ALIGN);
    if (need == (size_t)-1) {
        return NULL;
    }

    for (alloc_hdr_t *b = g_head; b != NULL; b = b->next) {
        if (!b->free) {
            continue;
        }

        char *bp = hdr_payload(b);
        char *be = bp + b->size;
        char *p = align_ptr(bp, alignment);

        /*
         * The block header must sit immediately before the aligned payload.
         * When p is not the start of the payload, the gap in front of it
         * must be large enough to become its own free block; otherwise push
         * the payload forward by whole alignment steps.
         */
        while (p != bp && (size_t)(p - bp) < HDR_SIZE + MIN_PAYLOAD) {
            char *next_p = p + alignment;
            if (next_p < p) {
                break; /* pointer wrap: this block cannot work */
            }
            p = next_p;
        }

        if ((uintptr_t)p + need < (uintptr_t)p ||
            p + need > be) {
            continue;
        }

        if (p == bp) {
            return use_block(b, need);
        }

        /* Split off a free prefix block that keeps header b. */
        alloc_hdr_t *mid = (alloc_hdr_t *)(p - HDR_SIZE);
        size_t prefix_size = (size_t)((char *)mid - bp);
        b->size = prefix_size;

        mid->free = 1;
        insert_after(b, mid);
        return use_block(mid, need);
    }
    return NULL;
}

static alloc_hdr_t *block_from_ptr(void *ptr) {
    if (!g_ready || !ptr) {
        return NULL;
    }
    char *p = (char *)ptr;
    if (((uintptr_t)p & (ALLOC_ALIGN - 1)) != 0) {
        return NULL;
    }
    if (p < g_pool_lo + HDR_SIZE || p > g_pool_hi) {
        return NULL;
    }
    alloc_hdr_t *b = (alloc_hdr_t *)(p - HDR_SIZE);
    if ((char *)b < g_pool_lo || (char *)b >= g_pool_hi) {
        return NULL;
    }
    if (hdr_payload(b) != p) {
        return NULL;
    }
    return b;
}

void allocator_free(void *ptr) {
    alloc_hdr_t *b = block_from_ptr(ptr);
    if (!b || b->free) {
        return;
    }
    b->free = 1;

    /* Coalesce with the following block when physically adjacent. */
    alloc_hdr_t *n = b->next;
    if (n && n->free && hdr_payload(b) + b->size == (char *)n) {
        b->size += HDR_SIZE + n->size;
        b->next = n->next;
        if (n->next) {
            n->next->prev = b;
        }
    }

    /* Coalesce with the preceding block when physically adjacent. */
    alloc_hdr_t *pv = b->prev;
    if (pv && pv->free && hdr_payload(pv) + pv->size == (char *)b) {
        pv->size += HDR_SIZE + b->size;
        pv->next = b->next;
        if (b->next) {
            b->next->prev = pv;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (!g_ready) {
        return NULL;
    }
    alloc_hdr_t *b = block_from_ptr(ptr);
    if (!b || b->free) {
        return NULL;
    }

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    size_t need = round_up_sz(new_size, ALLOC_ALIGN);
    if (need == (size_t)-1) {
        return NULL;
    }

    /* Shrink (or same size): split off a free tail in place. */
    if (need <= b->size) {
        split_after(b, need);
        return ptr;
    }

    /* Grow into an adjacent free successor if it is large enough. */
    alloc_hdr_t *n = b->next;
    if (n && n->free && hdr_payload(b) + b->size == (char *)n) {
        size_t total = b->size + HDR_SIZE + n->size;
        if (total >= need) {
            b->next = n->next;
            if (n->next) {
                n->next->prev = b;
            }
            b->size = total;
            split_after(b, need);
            return ptr;
        }
    }

    /* Relocate: allocate, copy the retained prefix, release the old block. */
    void *np = allocator_malloc(new_size);
    if (!np) {
        return NULL;
    }
    size_t copy = b->size < new_size ? b->size : new_size;
    memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
