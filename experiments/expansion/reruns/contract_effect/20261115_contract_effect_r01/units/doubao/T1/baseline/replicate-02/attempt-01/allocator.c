#include <stdint.h>
#include <string.h>

#include "allocator.h"

/*
 * Self-contained free-list style allocator over a caller-provided pool.
 *
 * The pool is carved into contiguous blocks, each prefixed by a header.
 * Payloads are 16-byte aligned (BASE_ALIGN). Blocks are found with
 * first-fit and split when large enough; free walks the chain and
 * coalesces adjacent free blocks. No system allocator, threads, signals
 * or atomics are used; all state lives in the pool or in file statics.
 */

#define BASE_ALIGN ((size_t)16)

typedef struct block_hdr {
    size_t size;       /* payload bytes reserved for this block (aligned) */
    size_t user_size;  /* size originally requested by the caller */
    int free;          /* nonzero when the block is available */
    int aligned;       /* nonzero for blocks handed out by aligned_alloc
                          whose payload starts after a gap */
} block_hdr_t;

#define HDR_SIZE ((sizeof(block_hdr_t) + (BASE_ALIGN - 1)) & ~(BASE_ALIGN - 1))

static unsigned char *g_pool;
static size_t g_pool_bytes;
static block_hdr_t *g_first;

static size_t align_up(size_t n)
{
    return (n + (BASE_ALIGN - 1)) & ~(BASE_ALIGN - 1);
}

static block_hdr_t *next_hdr(const block_hdr_t *h)
{
    unsigned char *end = (unsigned char *)h + HDR_SIZE + h->size;
    if (end >= g_pool + g_pool_bytes) {
        return NULL;
    }
    return (block_hdr_t *)end;
}

static void *payload_of(block_hdr_t *h)
{
    return (unsigned char *)h + HDR_SIZE;
}

/* Locate the block that owns ptr by scanning the in-pool chain. */
static block_hdr_t *header_of(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;

    for (block_hdr_t *h = g_first; h != NULL; h = next_hdr(h)) {
        unsigned char *start = (unsigned char *)h + HDR_SIZE;
        unsigned char *end = start + h->size;
        if (p >= start && p < end) {
            return h;
        }
    }
    return NULL;
}

/* First-fit allocation of an already aligned payload size. */
static block_hdr_t *alloc_block(size_t need)
{
    for (block_hdr_t *h = g_first; h != NULL; h = next_hdr(h)) {
        if (!h->free || h->size < need) {
            continue;
        }

        /* Split when a usable block plus header still fits. */
        if (h->size >= need + HDR_SIZE + BASE_ALIGN) {
            block_hdr_t *tail =
                (block_hdr_t *)((unsigned char *)h + HDR_SIZE + need);
            tail->size = h->size - need - HDR_SIZE;
            tail->user_size = 0;
            tail->free = 1;
            tail->aligned = 0;
            h->size = need;
        }

        h->free = 0;
        return h;
    }
    return NULL;
}

static void coalesce(void)
{
    block_hdr_t *h = g_first;

    while (h != NULL) {
        block_hdr_t *n = next_hdr(h);
        if (n != NULL && h->free && n->free) {
            h->size += HDR_SIZE + n->size;
            /* Stay on h: it may now merge with the next neighbour too. */
        } else {
            h = n;
        }
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_first = NULL;

    if (pool == NULL || pool_bytes < HDR_SIZE + BASE_ALIGN) {
        return;
    }

    uintptr_t raw = (uintptr_t)pool;
    uintptr_t aligned = (raw + (BASE_ALIGN - 1)) & ~(uintptr_t)(BASE_ALIGN - 1);
    size_t skip = (size_t)(aligned - raw);

    if (pool_bytes < skip + HDR_SIZE) {
        return;
    }

    g_first = (block_hdr_t *)aligned;
    g_first->size = pool_bytes - skip - HDR_SIZE;
    g_first->user_size = 0;
    g_first->free = 1;
    g_first->aligned = 0;
}

void *allocator_malloc(size_t size)
{
    if (g_first == NULL) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }

    size_t need = align_up(size);
    if (need > g_pool_bytes) {
        return NULL;
    }

    block_hdr_t *h = alloc_block(need);
    if (h == NULL) {
        return NULL;
    }
    h->user_size = size;
    h->aligned = 0;
    return payload_of(h);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_first == NULL || alignment == 0) {
        return NULL;
    }
    /* Alignment must be a power of two. */
    if ((alignment & (alignment - 1)) != 0) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }

    /* Ordinary payloads already satisfy every alignment up to BASE_ALIGN. */
    if (alignment <= BASE_ALIGN) {
        return allocator_malloc(size);
    }

    size_t asize = align_up(size);
    /* Reserve an extra alignment of slack for the alignment gap. */
    size_t need = asize + alignment;
    if (need > g_pool_bytes) {
        return NULL;
    }

    block_hdr_t *h = alloc_block(need);
    if (h == NULL) {
        return NULL;
    }
    h->aligned = 1;
    h->user_size = size;

    uintptr_t base = (uintptr_t)payload_of(h);
    uintptr_t p = (base + alignment - 1) & ~(uintptr_t)(alignment - 1);
    /* Keep room for the header pointer stored immediately before p. */
    if (p < base + BASE_ALIGN) {
        p += alignment;
    }

    if (p + asize > base + h->size) {
        h->free = 1;
        coalesce();
        return NULL;
    }

    /* Remember the real header so free/realloc can recover it. */
    ((block_hdr_t **)p)[-1] = h;
    return (void *)p;
}

void allocator_free(void *ptr)
{
    if (ptr == NULL || g_first == NULL) {
        return;
    }

    block_hdr_t *h = header_of(ptr);
    if (h == NULL || h->free) {
        return;
    }

    h->free = 1;
    h->aligned = 0;
    h->user_size = 0;
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (g_first == NULL) {
        return NULL;
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    block_hdr_t *h = header_of(ptr);
    if (h == NULL || h->free) {
        return NULL;
    }

    size_t copy_len = h->user_size < new_size ? h->user_size : new_size;
    size_t need = align_up(new_size);

    /* Try to keep the block in place when the new payload still fits. */
    int fits;
    if (h->aligned) {
        unsigned char *block_end = (unsigned char *)h + HDR_SIZE + h->size;
        fits = (unsigned char *)ptr + need <= block_end;
    } else {
        fits = h->size >= need;
    }

    if (fits) {
        h->user_size = new_size;
        return ptr;
    }

    /* Otherwise move the live bytes into a fresh block. */
    void *dest = allocator_malloc(new_size);
    if (dest == NULL) {
        return NULL;
    }
    memmove(dest, ptr, copy_len);
    allocator_free(ptr);
    return dest;
}
