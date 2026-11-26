/*
 * allocator.c - a small self-contained pool allocator.
 *
 * Bookkeeping rules (per contract):
 *  - no system allocator; all metadata lives inside the caller-provided
 *    pool (per-block headers) plus the fixed statics below,
 *  - single-threaded.
 *
 * Every block (live or free) starts with a BlockHeader followed by its
 * payload. Free blocks form an address-sorted singly linked list so
 * adjacent free blocks can be coalesced on free().
 *
 * Aligned allocations are carved so that the *payload itself* is
 * aligned: any leading slack is split back into the free list as an
 * ordinary free block. Thus aligned and plain blocks are uniform, and
 * free()/realloc() need no special tagging. The requested alignment is
 * recorded in the header so realloc() can preserve it.
 *
 * Live headers carry MAGIC_LIVE, free headers carry MAGIC_FREE; this
 * makes double frees and stale/foreign pointers harmless no-ops.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct BlockHeader BlockHeader;

struct BlockHeader {
    BlockHeader *next;  /* next free block (when free) */
    size_t       size;  /* usable payload bytes */
    size_t       align; /* alignment guaranteed for the payload */
    uintptr_t    magic; /* MAGIC_LIVE or MAGIC_FREE */
};

#define HEADER_SIZE (sizeof(BlockHeader))
#define ALIGN       (sizeof(void *))
#define MAGIC_LIVE  ((uintptr_t)0xA110CA7EDEADBEEFull)
#define MAGIC_FREE  ((uintptr_t)0xF4EEB10CADC0FFEEull)
#define MIN_PAYLOAD ((size_t)ALIGN)

/* Fixed statics owned by the allocator. */
static unsigned char *g_pool;       /* usable start of the pool */
static size_t         g_pool_size;  /* usable bytes in the pool */
static BlockHeader   *g_free_list;  /* address-sorted free list */

static void header_init(BlockHeader *b, size_t size, size_t align,
                        uintptr_t magic)
{
    b->next = NULL;
    b->size = size;
    b->align = align;
    b->magic = magic;
}

static size_t round_up_size_helper(size_t v)
{
    return (v + (ALIGN - 1)) & ~(size_t)(ALIGN - 1);
}

/* Bytes needed to reach the next multiple of `alignment` from `u`.
 * Computed with masks so it cannot overflow. */
static size_t align_gap(uintptr_t u, size_t alignment)
{
    return (size_t)((-(uintptr_t)u) & (uintptr_t)(alignment - 1));
}

/* Is h a plausible *live* header fully inside our pool? */
static int header_valid(const BlockHeader *h)
{
    uintptr_t u = (uintptr_t)h;
    uintptr_t end = (uintptr_t)g_pool + g_pool_size;

    if (h == NULL || g_pool == NULL)
        return 0;
    if (u < (uintptr_t)g_pool || u > end - HEADER_SIZE)
        return 0;
    if ((u & (ALIGN - 1)) != 0)
        return 0;
    if (h->magic != MAGIC_LIVE)
        return 0;
    return h->size <= (size_t)(end - (u + HEADER_SIZE));
}

/* Recover the live block header for a pointer we returned earlier.
 * Never dereferences memory outside the pool. */
static BlockHeader *find_header(void *ptr)
{
    uintptr_t u = (uintptr_t)ptr;
    BlockHeader *h;

    if (ptr == NULL || g_pool == NULL)
        return NULL;
    if (u < (uintptr_t)g_pool + HEADER_SIZE ||
        u >= (uintptr_t)g_pool + g_pool_size)
        return NULL;
    if ((u & (ALIGN - 1)) != 0)
        return NULL;
    h = (BlockHeader *)(u - HEADER_SIZE);
    return header_valid(h) ? h : NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p;
    size_t loss;

    g_pool = (unsigned char *)pool;
    g_pool_size = pool_bytes;
    g_free_list = NULL;

    if (g_pool == NULL) {
        g_pool_size = 0;
        return;
    }

    /* Align the usable pool start up to ALIGN; drop unusable head. */
    p = (uintptr_t)g_pool;
    loss = align_gap(p, ALIGN);
    if (loss >= g_pool_size) {
        g_pool_size = 0;
        return;
    }
    g_pool += loss;
    g_pool_size -= loss;

    if (g_pool_size >= HEADER_SIZE + MIN_PAYLOAD) {
        BlockHeader *b = (BlockHeader *)g_pool;
        header_init(b, g_pool_size - HEADER_SIZE, ALIGN, MAGIC_FREE);
        g_free_list = b;
    } else {
        g_pool_size = 0;
    }
}

/* Unlink b (with predecessor prev) from the free list, split off a
 * tail free block if it fits, mark b live, and return its payload. */
static void *take_block(BlockHeader *prev, BlockHeader *b, size_t need,
                        size_t align)
{
    BlockHeader *next = b->next;

    if (b->size - need >= HEADER_SIZE + MIN_PAYLOAD) {
        BlockHeader *rest = (BlockHeader *)((unsigned char *)b +
                                            HEADER_SIZE + need);
        header_init(rest, b->size - need - HEADER_SIZE, ALIGN, MAGIC_FREE);
        rest->next = next;
        b->size = need;
        next = rest;
    }
    if (prev != NULL)
        prev->next = next;
    else
        g_free_list = next;

    b->next = NULL;
    b->align = align;
    b->magic = MAGIC_LIVE;
    return (unsigned char *)b + HEADER_SIZE;
}

void *allocator_malloc(size_t size)
{
    BlockHeader *prev = NULL;
    BlockHeader *b;
    size_t need;

    if (size == 0)
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    need = round_up_size_helper(size);

    for (b = g_free_list; b != NULL; prev = b, b = b->next) {
        if (b->size >= need)
            return take_block(prev, b, need, ALIGN);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    BlockHeader *prev = NULL;
    BlockHeader *b;
    size_t need;

    if (size == 0)
        return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void*). */
    if (alignment < ALIGN || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment > g_pool_size)
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    need = round_up_size_helper(size);

    for (b = g_free_list; b != NULL; prev = b, b = b->next) {
        uintptr_t start = (uintptr_t)b + HEADER_SIZE;
        size_t gap = align_gap(start, alignment);
        size_t total;
        unsigned char *payload;
        BlockHeader *nh;

        /* Leave room for a header in front of the aligned payload if
         * the natural gap is too small to hold one. */
        if (gap != 0 && gap < HEADER_SIZE)
            gap = HEADER_SIZE + align_gap(start + HEADER_SIZE, alignment);
        if (gap > b->size || need > b->size - gap)
            continue;

        total = b->size - gap;
        payload = (unsigned char *)start + gap;

        if (gap == 0)
            return take_block(prev, b, need, alignment);

        /* Front slack stays in the free list as a smaller free block. */
        nh = (BlockHeader *)(payload - HEADER_SIZE);
        b->size = gap - HEADER_SIZE;
        header_init(nh, total, alignment, MAGIC_LIVE);

        /* Split the tail off if it can still hold a block; the new
         * free block sits between b and b->next in address order. */
        if (total - need >= HEADER_SIZE + MIN_PAYLOAD) {
            BlockHeader *rest = (BlockHeader *)(payload + need);
            header_init(rest, total - need - HEADER_SIZE, ALIGN,
                        MAGIC_FREE);
            rest->next = b->next;
            b->next = rest;
            nh->size = need;
        }
        return payload;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    BlockHeader *h, *prev, *cur;

    if (ptr == NULL)
        return;
    h = find_header(ptr);
    if (h == NULL)
        return; /* not a live pointer this allocator returned */

    /* Mark free first so a repeated free() of the same pointer is a
     * no-op instead of corrupting the free list. */
    h->magic = MAGIC_FREE;

    /* Insert h into the address-sorted free list. */
    prev = NULL;
    cur = g_free_list;
    while (cur != NULL && (uintptr_t)cur < (uintptr_t)h) {
        prev = cur;
        cur = cur->next;
    }
    h->next = cur;
    if (prev != NULL)
        prev->next = h;
    else
        g_free_list = h;

    /* Coalesce with the successor. */
    if (cur != NULL &&
        (unsigned char *)h + HEADER_SIZE + h->size == (unsigned char *)cur) {
        h->size += HEADER_SIZE + cur->size;
        h->next = cur->next;
    }

    /* Coalesce with the predecessor; relink past the absorbed h. */
    if (prev != NULL &&
        (unsigned char *)prev + HEADER_SIZE + prev->size ==
            (unsigned char *)h) {
        prev->size += HEADER_SIZE + h->size;
        prev->next = h->next;
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    BlockHeader *h;
    size_t old_size, align;
    void *n;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    h = find_header(ptr);
    if (h == NULL)
        return NULL;

    old_size = h->size;
    if (new_size <= old_size)
        return ptr; /* fits already */

    /* Preserve the alignment guarantee of the original block. */
    align = h->align;
    if (align > ALIGN)
        n = allocator_aligned_alloc(align, new_size);
    else
        n = allocator_malloc(new_size);
    if (n == NULL)
        return NULL; /* old block untouched */

    memcpy(n, ptr, old_size);
    allocator_free(ptr);
    return n;
}
