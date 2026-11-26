#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into contiguous blocks, each prefixed by a block_hdr_t
 * (sized to ALLOC_ALIGN bytes). Blocks form an implicit list: the next header
 * lives at (char*)hdr + HDR_SIZE + hdr->size. Allocation is first-fit with
 * splitting; free marks the block free and coalesces with both neighbours.
 *
 * Aligned allocations over-allocate one block and return an aligned address
 * inside its payload; three words immediately before that address hold a
 * magic marker, the owning block header, and the requested alignment so that
 * free/realloc can resolve the pointer back to its header.
 */

#define ALLOC_ALIGN ((size_t)16u)
#define HDR_MAGIC   0xA110CA7Eu
#define ALN_MAGIC   ((uintptr_t)0x5A17EDC05A17EDC0ULL)
#define WORD        ((size_t)sizeof(uintptr_t))
#define MIN_PAYLOAD ALLOC_ALIGN

typedef struct block_hdr {
    size_t   size;   /* payload size in bytes (does not include the header) */
    uint32_t magic;
    uint32_t used;   /* 1 = allocated, 0 = free */
} block_hdr_t;

#define HDR_SIZE ((size_t)((sizeof(block_hdr_t) + (ALLOC_ALIGN - 1u)) \
                           & ~(ALLOC_ALIGN - 1u)))

static uintptr_t    g_start; /* first usable (aligned) byte of the pool */
static uintptr_t    g_end;   /* one past the last byte of the pool */
static block_hdr_t *g_head;  /* first block header */

static size_t align_up(size_t x, size_t a) {
    return (x + (a - 1u)) & ~(a - 1u);
}

static block_hdr_t *next_hdr(const block_hdr_t *h) {
    return (block_hdr_t *)((const unsigned char *)h + HDR_SIZE + h->size);
}

/* True iff h is the header of a real block in the implicit block list. */
static int valid_hdr(const block_hdr_t *h) {
    const block_hdr_t *p;
    uintptr_t u = (uintptr_t)h;

    if (u < g_start || u >= g_end)
        return 0;
    if ((u - g_start) % ALLOC_ALIGN != 0u)
        return 0;

    p = g_head;
    while ((uintptr_t)p < g_end) {
        if (p->magic != HDR_MAGIC)
            return 0;
        if (p == h)
            return 1;
        p = next_hdr(p);
    }
    return 0;
}

/*
 * Resolve a user pointer to its block header.  If the pointer came from
 * allocator_aligned_alloc, *out_alignment receives that alignment (0 for
 * ordinary allocations).
 */
static block_hdr_t *resolve_ptr(void *ptr, size_t *out_alignment) {
    uintptr_t u = (uintptr_t)ptr;
    uintptr_t *w;
    block_hdr_t *h;

    if (out_alignment)
        *out_alignment = 0u;

    if (u >= g_start + 3u * WORD && u < g_end) {
        w = (uintptr_t *)ptr;
        if (w[-3] == ALN_MAGIC) {
            h = (block_hdr_t *)w[-2];
            if (valid_hdr(h)) {
                if (out_alignment)
                    *out_alignment = (size_t)w[-1];
                return h;
            }
        }
    }

    h = (block_hdr_t *)((unsigned char *)ptr - HDR_SIZE);
    return valid_hdr(h) ? h : NULL;
}

/* Carve asize bytes (already aligned) off the front of free block h. */
static void use_block(block_hdr_t *h, size_t asize) {
    size_t rem = h->size - asize;

    if (rem >= HDR_SIZE + MIN_PAYLOAD) {
        block_hdr_t *n = (block_hdr_t *)((unsigned char *)h + HDR_SIZE + asize);
        n->size  = rem - HDR_SIZE;
        n->magic = HDR_MAGIC;
        n->used  = 0;
        h->size  = asize;
    }
    h->used = 1;
}

static block_hdr_t *first_fit(size_t asize) {
    block_hdr_t *h = g_head;

    while ((uintptr_t)h < g_end) {
        if (!h->used && h->size >= asize)
            return h;
        h = next_hdr(h);
    }
    return NULL;
}

/* Mark a header free and coalesce with the following and preceding blocks. */
static void free_hdr(block_hdr_t *h) {
    block_hdr_t *n;
    block_hdr_t *p;
    block_hdr_t *prev = NULL;

    h->used = 0;

    n = next_hdr(h);
    if ((uintptr_t)n < g_end && n->magic == HDR_MAGIC && !n->used) {
        h->size += HDR_SIZE + n->size;
        n->magic = 0;
    }

    p = g_head;
    while ((uintptr_t)p < g_end) {
        if (p == h)
            break;
        prev = p;
        p = next_hdr(p);
    }
    if (prev != NULL && !prev->used) {
        prev->size += HDR_SIZE + h->size;
        h->magic = 0;
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t start;
    uintptr_t end;

    g_start = 0u;
    g_end   = 0u;
    g_head  = NULL;

    if (pool == NULL || pool_bytes == 0u)
        return;

    start = ((uintptr_t)pool + (ALLOC_ALIGN - 1u)) & ~(ALLOC_ALIGN - 1u);
    end   = (uintptr_t)pool + pool_bytes;

    if (end <= start || (end - start) < HDR_SIZE + MIN_PAYLOAD)
        return;

    g_start = start;
    g_end   = end;
    g_head  = (block_hdr_t *)start;
    g_head->size  = (end - start) - HDR_SIZE;
    g_head->magic = HDR_MAGIC;
    g_head->used  = 0;
}

void *allocator_malloc(size_t size) {
    size_t asize;
    block_hdr_t *h;

    if (g_head == NULL)
        return NULL;
    if (size == 0u)
        size = 1u;

    asize = align_up(size, ALLOC_ALIGN);
    if (asize < size) /* overflow */
        return NULL;

    h = first_fit(asize);
    if (h == NULL)
        return NULL;

    use_block(h, asize);
    return (unsigned char *)h + HDR_SIZE;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t need;
    size_t asize;
    block_hdr_t *h;
    uintptr_t raw;
    uintptr_t p;
    uintptr_t *w;

    if (g_head == NULL)
        return NULL;
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u)
        return NULL; /* alignment must be a power of two */
    if (alignment < ALLOC_ALIGN)
        alignment = ALLOC_ALIGN;
    if (size == 0u)
        size = 1u;

    /* Room for the payload, the alignment slide, and the 3-word back record. */
    if (size > SIZE_MAX - alignment - 3u * WORD - ALLOC_ALIGN)
        return NULL;
    need  = size + alignment + 3u * WORD;
    asize = align_up(need, ALLOC_ALIGN);
    if (asize < need)
        return NULL;

    h = first_fit(asize);
    if (h == NULL)
        return NULL;
    use_block(h, asize);

    raw = (uintptr_t)h + HDR_SIZE;
    p   = (raw + 3u * WORD + (alignment - 1u)) & ~(alignment - 1u);
    if (p + size > raw + h->size) { /* cannot happen given asize above */
        free_hdr(h);
        return NULL;
    }

    w     = (uintptr_t *)p;
    w[-3] = ALN_MAGIC;
    w[-2] = (uintptr_t)h;
    w[-1] = (uintptr_t)alignment;
    return (void *)p;
}

void allocator_free(void *ptr) {
    block_hdr_t *h;

    if (ptr == NULL)
        return;

    h = resolve_ptr(ptr, NULL);
    if (h == NULL || !h->used)
        return; /* invalid or double free: ignore */

    free_hdr(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_hdr_t *h;
    size_t alignment;
    size_t asize;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }

    h = resolve_ptr(ptr, &alignment);
    if (h == NULL)
        return NULL;

    /* Pointer returned by allocator_aligned_alloc: re-create an aligned one. */
    if (alignment != 0u) {
        void *np;
        size_t usable;
        size_t copy;

        np = allocator_aligned_alloc(alignment, new_size);
        if (np == NULL)
            return NULL;
        usable = (size_t)((unsigned char *)h + HDR_SIZE + h->size
                          - (unsigned char *)ptr);
        copy   = new_size < usable ? new_size : usable;
        memcpy(np, ptr, copy);
        free_hdr(h);
        return np;
    }

    asize = align_up(new_size, ALLOC_ALIGN);
    if (asize < new_size)
        return NULL;

    /* Shrink (or same size): split the trailing space off when worthwhile. */
    if (asize <= h->size) {
        size_t rem = h->size - asize;
        if (rem >= HDR_SIZE + MIN_PAYLOAD) {
            block_hdr_t *n = (block_hdr_t *)((unsigned char *)h + HDR_SIZE
                                             + asize);
            block_hdr_t *nn;
            n->size  = rem - HDR_SIZE;
            n->magic = HDR_MAGIC;
            n->used  = 0;
            h->size  = asize;
            nn = next_hdr(n);
            if ((uintptr_t)nn < g_end && nn->magic == HDR_MAGIC
                && !nn->used) {
                n->size += HDR_SIZE + nn->size;
                nn->magic = 0;
            }
        }
        return ptr;
    }

    /* Grow in place if the following block is free and large enough. */
    {
        block_hdr_t *n = next_hdr(h);
        if ((uintptr_t)n < g_end && n->magic == HDR_MAGIC && !n->used
            && h->size + HDR_SIZE + n->size >= asize) {
            h->size += HDR_SIZE + n->size;
            n->magic = 0;
            use_block(h, asize);
            return ptr;
        }
    }

    /* Otherwise relocate. */
    {
        void *np = allocator_malloc(new_size);
        size_t copy;
        if (np == NULL)
            return NULL;
        copy = h->size < new_size ? h->size : new_size;
        memcpy(np, ptr, copy);
        free_hdr(h);
        return np;
    }
}
