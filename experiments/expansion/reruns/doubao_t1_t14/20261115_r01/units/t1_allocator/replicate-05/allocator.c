#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into contiguous blocks, each prefixed by a 16-byte
 * header (blk_t). Blocks are kept in physical order through the ->next
 * pointer (implicit list). Payload sizes are rounded up to 16 bytes, so
 * the low bit of hsize is free to hold the free/used flag.
 *
 * Allocation is first-fit with splitting; free marks the block free and
 * coalesces with both physical neighbours when they are free.
 *
 * aligned_alloc over-allocates (size + alignment - 1) and returns an
 * aligned address inside the block payload. free/realloc locate the
 * owning block by a range search, so no per-pointer alias header is
 * needed.
 */

#define ALIGNMENT      16u
#define HDR_SIZE       16u
#define MIN_PAYLOAD    16u
#define FREE_BIT       1UL

typedef struct blk {
    size_t hsize;       /* payload size (multiple of 16) | FREE_BIT */
    struct blk *next;   /* next physical block, NULL at pool end */
} blk_t;

static unsigned char *g_pool;
static size_t         g_pool_bytes;
static blk_t         *g_head;

static size_t round_up_16(size_t n)
{
    return (n + (ALIGNMENT - 1u)) & ~(size_t)(ALIGNMENT - 1u);
}

static size_t payload_size(const blk_t *b)
{
    return b->hsize & ~(size_t)FREE_BIT;
}

static int block_is_free(const blk_t *b)
{
    return (b->hsize & FREE_BIT) != 0;
}

static void mark_used(blk_t *b, size_t size)
{
    b->hsize = size;
}

static void mark_free(blk_t *b, size_t size)
{
    b->hsize = size | FREE_BIT;
}

static unsigned char *block_payload(blk_t *b)
{
    return (unsigned char *)b + HDR_SIZE;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_head = NULL;

    if (!pool)
        return;

    /* Headers and payloads are kept 16-byte aligned. */
    uintptr_t base = (uintptr_t)pool;
    uintptr_t aligned = (base + (ALIGNMENT - 1u)) &
                        ~(uintptr_t)(ALIGNMENT - 1u);
    size_t pad = (size_t)(aligned - base);
    if (pad >= pool_bytes)
        return;

    size_t avail = pool_bytes - pad;
    if (avail < HDR_SIZE + MIN_PAYLOAD)
        return;

    size_t first_size = (avail - HDR_SIZE) & ~(size_t)(ALIGNMENT - 1u);
    if (first_size < MIN_PAYLOAD)
        return;

    g_head = (blk_t *)aligned;
    g_head->next = NULL;
    mark_free(g_head, first_size);
}

/* Find the physical block whose payload range contains ptr. */
static blk_t *find_block(const void *ptr, blk_t **prev_out)
{
    blk_t *prev = NULL;
    for (blk_t *b = g_head; b != NULL; prev = b, b = b->next) {
        unsigned char *start = block_payload(b);
        unsigned char *p = (unsigned char *)ptr;
        if (p >= start && p < start + payload_size(b)) {
            if (prev_out)
                *prev_out = prev;
            return b;
        }
    }
    if (prev_out)
        *prev_out = NULL;
    return NULL;
}

void *allocator_malloc(size_t size)
{
    if (g_head == NULL || size == 0)
        return NULL;

    if (size > SIZE_MAX - (ALIGNMENT - 1u))
        return NULL;                       /* rounding would overflow */

    size_t need = round_up_16(size);
    if (need < MIN_PAYLOAD)
        need = MIN_PAYLOAD;

    for (blk_t *b = g_head; b != NULL; b = b->next) {
        if (!block_is_free(b))
            continue;

        size_t cap = payload_size(b);
        if (cap < need)
            continue;

        /* Split when the remainder can hold a header plus payload. */
        if (cap - need >= HDR_SIZE + MIN_PAYLOAD) {
            blk_t *nb = (blk_t *)(block_payload(b) + need);
            nb->next = b->next;
            mark_free(nb, cap - need - HDR_SIZE);
            b->next = nb;
            mark_used(b, need);
        } else {
            mark_used(b, cap);
        }
        return block_payload(b);
    }

    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_head == NULL || size == 0 || alignment == 0)
        return NULL;
    if ((alignment & (alignment - 1u)) != 0)
        return NULL;                       /* must be a power of two */
    if (alignment < ALIGNMENT)
        alignment = ALIGNMENT;
    if (size > SIZE_MAX - (alignment - 1u))
        return NULL;                       /* overflow guard */

    /* Worst-case alignment shift is alignment - 1 bytes. */
    size_t need = round_up_16(size + alignment - 1u);
    unsigned char *raw = allocator_malloc(need);
    if (raw == NULL)
        return NULL;

    uintptr_t aligned = ((uintptr_t)raw + (alignment - 1u)) &
                        ~(uintptr_t)(alignment - 1u);
    return (void *)aligned;
}

void allocator_free(void *ptr)
{
    if (ptr == NULL || g_head == NULL)
        return;

    blk_t *prev = NULL;
    blk_t *b = find_block(ptr, &prev);
    if (b == NULL || block_is_free(b))
        return;                           /* unowned pointer: ignore */

    size_t size = payload_size(b);
    mark_free(b, size);

    /* Coalesce with the next physical block. */
    blk_t *n = b->next;
    if (n != NULL && block_is_free(n)) {
        b->next = n->next;
        mark_free(b, size + HDR_SIZE + payload_size(n));
    }

    /* Coalesce with the previous physical block. */
    if (prev != NULL && block_is_free(prev)) {
        prev->next = b->next;
        mark_free(prev, payload_size(prev) + HDR_SIZE + payload_size(b));
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (g_head == NULL)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - (ALIGNMENT - 1u))
        return NULL;                       /* rounding would overflow */

    blk_t *b = find_block(ptr, NULL);
    if (b == NULL)
        return NULL;

    unsigned char *start = block_payload(b);
    size_t offset = (size_t)((unsigned char *)ptr - start);
    size_t need = round_up_16(new_size);
    size_t cap = payload_size(b);

    /* Fits in the current block. */
    if (cap >= offset + need)
        return ptr;

    /*
     * Try absorbing the adjacent free block to grow in place. Only safe
     * when ptr is the block's payload start (offset 0): otherwise the new
     * boundary would not be 16-byte aligned, breaking header layout.
     */
    blk_t *n = b->next;
    if (offset == 0 && n != NULL && block_is_free(n)) {
        size_t combined = cap + HDR_SIZE + payload_size(n);
        if (combined >= need) {
            b->next = n->next;
            if (combined - need >= HDR_SIZE + MIN_PAYLOAD) {
                blk_t *nb = (blk_t *)(block_payload(b) + need);
                nb->next = b->next;
                mark_free(nb, combined - need - HDR_SIZE);
                b->next = nb;
                mark_used(b, need);
            } else {
                mark_used(b, combined);
            }
            return ptr;
        }
    }

    /* Otherwise move to a fresh block; the old one stays intact on failure. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;

    size_t old_avail = cap - offset;
    memcpy(np, ptr, new_size < old_avail ? new_size : old_avail);
    allocator_free(ptr);
    return np;
}
