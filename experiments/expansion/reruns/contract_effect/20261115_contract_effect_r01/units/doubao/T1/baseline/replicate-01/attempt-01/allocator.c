#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Self-contained pool allocator.
 *
 * The pool is carved into physically contiguous blocks.  Each block starts
 * with a header_t; the user payload begins HEADER_SIZE bytes after the block
 * start, so every payload is 16-byte aligned by construction.  Free blocks
 * are found with first-fit; blocks are split on allocation and coalesced on
 * free.  All bookkeeping lives inside the pool or in the static variables
 * below.  No system allocator, threads, signals, atomics, or file I/O.
 */

#define ALLOC_ALIGN   ((size_t)16)
#define MIN_PAYLOAD   ((size_t)16)

/* Padded stride so the payload following a header is always ALLOC_ALIGN-aligned. */
#define HEADER_SIZE   ((sizeof(header_t) + (ALLOC_ALIGN - 1)) & ~(ALLOC_ALIGN - 1))

#define FLAG_FREE     ((size_t)0)
#define FLAG_USED     ((size_t)1)

typedef struct alloc_header {
    size_t size;   /* payload bytes of this block */
    size_t flags;  /* FLAG_FREE or FLAG_USED */
} header_t;

static unsigned char *g_base; /* first header in the pool */
static unsigned char *g_end;  /* one past the managed region */

static size_t round_up(size_t x, size_t a) {
    return (x + (a - 1)) & ~(a - 1);
}

/* Round a user request up to the payload granularity; reject overflow. */
static int round_request(size_t size, size_t *out) {
    if (size > (size_t)-1 - (ALLOC_ALIGN - 1)) {
        return 0;
    }
    if (size == 0) {
        size = 1;
    }
    *out = round_up(size, ALLOC_ALIGN);
    return 1;
}

static unsigned char *block_payload(const header_t *h) {
    return (unsigned char *)h + HEADER_SIZE;
}

/* Physically next block, or NULL at the end of the pool. */
static header_t *block_next(const header_t *h) {
    unsigned char *p = (unsigned char *)h + HEADER_SIZE + h->size;
    if (p >= g_end) {
        return NULL;
    }
    return (header_t *)p;
}

/* If h is free and its physical neighbour is free, merge them. */
static void coalesce_forward(header_t *h) {
    header_t *n;
    if (h->flags != FLAG_FREE) {
        return;
    }
    n = block_next(h);
    if (n != NULL && n->flags == FLAG_FREE) {
        h->size += HEADER_SIZE + n->size;
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t raw;
    uintptr_t start;
    uintptr_t end;

    if (pool == NULL) {
        g_base = NULL;
        g_end = NULL;
        return;
    }
    raw = (uintptr_t)pool;
    if (pool_bytes > (uintptr_t)-1 - raw) {
        g_base = NULL;
        g_end = NULL;
        return;
    }

    start = (raw + (ALLOC_ALIGN - 1)) & ~(uintptr_t)(ALLOC_ALIGN - 1);
    end = (raw + (uintptr_t)pool_bytes) & ~(uintptr_t)(ALLOC_ALIGN - 1);

    if (end <= start + HEADER_SIZE) {
        g_base = NULL;
        g_end = NULL;
        return;
    }

    g_base = (unsigned char *)start;
    g_end = (unsigned char *)end;

    {
        header_t *h = (header_t *)g_base;
        h->size = (size_t)(g_end - g_base) - HEADER_SIZE;
        h->flags = FLAG_FREE;
    }
}

void *allocator_malloc(size_t size) {
    size_t need;
    header_t *h;

    if (g_base == NULL || !round_request(size, &need)) {
        return NULL;
    }

    for (h = (header_t *)g_base; h != NULL; h = block_next(h)) {
        if (h->flags != FLAG_FREE || h->size < need) {
            continue;
        }

        if (h->size >= need + HEADER_SIZE + MIN_PAYLOAD) {
            header_t *split = (header_t *)(block_payload(h) + need);
            split->size = h->size - need - HEADER_SIZE;
            split->flags = FLAG_FREE;
            h->size = need;
            coalesce_forward(split);
        }

        h->flags = FLAG_USED;
        return (void *)block_payload(h);
    }

    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t need;
    header_t *h;

    if (g_base == NULL) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL; /* alignment must be a power of two */
    }
    if (alignment < ALLOC_ALIGN) {
        alignment = ALLOC_ALIGN;
    }
    if (!round_request(size, &need)) {
        return NULL;
    }

    for (h = (header_t *)g_base; h != NULL; h = block_next(h)) {
        unsigned char *payload;
        unsigned char *aligned;
        size_t gap;
        size_t orig;

        if (h->flags != FLAG_FREE) {
            continue;
        }

        orig = h->size;
        payload = block_payload(h);
        aligned = (unsigned char *)(
            ((uintptr_t)payload + (alignment - 1)) & ~(uintptr_t)(alignment - 1));

        /*
         * Either the payload already has the requested alignment (gap == 0),
         * or a free front block (header plus minimum payload) must fit
         * before the aligned header.  Advance until one condition holds.
         */
        for (;;) {
            gap = (size_t)(aligned - payload);
            if (gap == 0 || gap >= HEADER_SIZE + MIN_PAYLOAD) {
                break;
            }
            aligned += alignment;
        }

        if (gap > orig || orig - gap < need) {
            continue; /* this block cannot satisfy the request */
        }

        if (gap == 0) {
            /* Existing payload is already aligned: allocate h in place. */
            if (orig >= need + HEADER_SIZE + MIN_PAYLOAD) {
                header_t *split = (header_t *)(payload + need);
                split->size = orig - need - HEADER_SIZE;
                split->flags = FLAG_FREE;
                h->size = need;
                coalesce_forward(split);
            }
            h->flags = FLAG_USED;
            return (void *)payload;
        } else {
            header_t *front = h;
            header_t *ah = (header_t *)(aligned - HEADER_SIZE);
            size_t consumed = gap + need;

            front->size = gap - HEADER_SIZE;
            front->flags = FLAG_FREE;

            ah->size = need;
            ah->flags = FLAG_USED;

            if (orig - consumed >= HEADER_SIZE + MIN_PAYLOAD) {
                header_t *tail = (header_t *)(aligned + need);
                tail->size = orig - consumed - HEADER_SIZE;
                tail->flags = FLAG_FREE;
                coalesce_forward(tail);
            }

            return (void *)aligned;
        }
    }

    return NULL;
}

void allocator_free(void *ptr) {
    header_t *h;
    header_t *p;

    if (ptr == NULL || g_base == NULL) {
        return;
    }

    h = (header_t *)((unsigned char *)ptr - HEADER_SIZE);
    h->flags = FLAG_FREE;

    coalesce_forward(h);

    /* Walk from the base to find the physical predecessor and merge. */
    for (p = (header_t *)g_base; p != NULL; p = block_next(p)) {
        header_t *nx = block_next(p);
        if (nx == h) {
            if (p->flags == FLAG_FREE) {
                p->size += HEADER_SIZE + h->size;
            }
            break;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    header_t *h;
    size_t old_size;
    size_t need;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (g_base == NULL) {
        return NULL;
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!round_request(new_size, &need)) {
        return NULL;
    }

    h = (header_t *)((unsigned char *)ptr - HEADER_SIZE);
    old_size = h->size;

    if (need <= old_size) {
        /* Shrink in place and release the trailing part. */
        if (old_size - need >= HEADER_SIZE + MIN_PAYLOAD) {
            header_t *split = (header_t *)((unsigned char *)ptr + need);
            split->size = old_size - need - HEADER_SIZE;
            split->flags = FLAG_FREE;
            h->size = need;
            coalesce_forward(split);
        }
        return ptr;
    }

    /* Try to grow in place by absorbing a free physical neighbour. */
    {
        header_t *n = block_next(h);
        if (n != NULL && n->flags == FLAG_FREE &&
            old_size + HEADER_SIZE + n->size >= need) {

            h->size += HEADER_SIZE + n->size;

            if (h->size - need >= HEADER_SIZE + MIN_PAYLOAD) {
                header_t *split =
                    (header_t *)((unsigned char *)ptr + need);
                split->size = h->size - need - HEADER_SIZE;
                split->flags = FLAG_FREE;
                h->size = need;
                coalesce_forward(split);
            }
            return ptr;
        }
    }

    /* Otherwise relocate: allocate, copy the old contents, free the old. */
    {
        void *np = allocator_malloc(new_size);
        if (np == NULL) {
            return NULL;
        }
        memcpy(np, ptr, old_size);
        allocator_free(ptr);
        return np;
    }
}
