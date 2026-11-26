#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator: implicit free list with boundary tags.
 *
 * Block layout (all block sizes are multiples of 16):
 *
 *   +------------------+ <- block start (16-aligned)
 *   | header  size_t   |   encoded block size, low bit = free flag
 *   | pad     size_t   |   keeps the payload 16-aligned
 *   +------------------+
 *   | payload ...      | <- pointer returned to the caller
 *   |                  |
 *   +------------------+
 *   | footer  size_t   |   same encoded value as the header
 *   +------------------+
 *
 * Free and used blocks both carry header and footer tags, so free() can
 * coalesce with the following block in O(1) and with the predecessor by a
 * linear scan. All metadata lives inside the caller-provided pool; there are
 * no system allocator calls, threads, signals, or I/O.
 */

#define ALIGN        16u
#define HDR_SIZE     16u
#define FTR_SIZE     8u
#define MIN_BLOCK    32u                /* HDR + min payload + FTR, rounded up */
#define FREE_BIT     ((size_t)1)
#define OVERHEAD     (HDR_SIZE + FTR_SIZE)

static unsigned char *g_start;          /* first block, 16-aligned */
static unsigned char *g_end;            /* one past the pool, 16-aligned */

static size_t read_tag(const unsigned char *p)
{
    size_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void write_tag(unsigned char *p, size_t v)
{
    memcpy(p, &v, sizeof(v));
}

static size_t block_size(const unsigned char *b)
{
    return read_tag(b) & ~(size_t)FREE_BIT;
}

static int block_is_free(const unsigned char *b)
{
    return (int)(read_tag(b) & FREE_BIT);
}

static unsigned char *payload_of(unsigned char *b)
{
    return b + HDR_SIZE;
}

static unsigned char *block_of(void *ptr)
{
    return (unsigned char *)ptr - HDR_SIZE;
}

/* Write matching header/footer tags describing a block of `size` bytes. */
static void encode_block(unsigned char *b, size_t size, int is_free)
{
    size_t tag = size | (is_free ? FREE_BIT : 0u);
    write_tag(b, tag);
    write_tag(b + size - FTR_SIZE, tag);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base = (uintptr_t)pool;
    uintptr_t start = (base + (ALIGN - 1u)) & ~(uintptr_t)(ALIGN - 1u);
    uintptr_t end = (base + pool_bytes) & ~(uintptr_t)(ALIGN - 1u);

    if (start >= end || (size_t)(end - start) < MIN_BLOCK) {
        g_start = NULL;               /* unusable pool: every alloc fails */
        g_end = NULL;
        return;
    }

    g_start = (unsigned char *)start;
    g_end = (unsigned char *)end;
    encode_block(g_start, (size_t)(g_end - g_start), 1);
}

static void *alloc_core(size_t size, size_t alignment)
{
    if (g_start == NULL)
        return NULL;

    if (alignment == 0u)
        alignment = ALIGN;
    if ((alignment & (alignment - 1u)) != 0u)
        return NULL;                  /* alignment must be a power of two */
    if (alignment < ALIGN)
        alignment = ALIGN;            /* every payload is already 16-aligned */
    if (size > SIZE_MAX - (OVERHEAD + ALIGN))
        return NULL;                  /* overflow guard */

    size_t need = (size + OVERHEAD + (ALIGN - 1u)) & ~(ALIGN - 1u);
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;

    for (unsigned char *b = g_start; b < g_end; b += block_size(b)) {
        if (!block_is_free(b))
            continue;

        size_t bsz = block_size(b);
        unsigned char *bend = b + bsz;

        /* Aligned payload position inside this free block. */
        uintptr_t paddr =
            ((uintptr_t)payload_of(b) + (alignment - 1u)) &
            ~(uintptr_t)(alignment - 1u);
        size_t lead = (size_t)(paddr - (uintptr_t)payload_of(b));

        /*
         * The bytes before the aligned payload must either be zero or form a
         * full free block; bump to the next alignment boundary otherwise.
         */
        while (lead != 0u && lead < MIN_BLOCK) {
            paddr += alignment;
            lead = (size_t)(paddr - (uintptr_t)payload_of(b));
        }

        unsigned char *nb = (unsigned char *)paddr - HDR_SIZE;
        if (nb < b)
            continue;
        size_t avail = (size_t)(bend - nb);
        if (avail < need)
            continue;

        if (nb > b) {                 /* split off a leading free block */
            size_t lead_size = (size_t)(nb - b);   /* == lead, >= MIN_BLOCK */
            encode_block(b, lead_size, 1);
        }

        size_t remainder = avail - need;
        if (remainder >= MIN_BLOCK) {
            encode_block(nb, need, 0);
            encode_block(nb + need, remainder, 1); /* trailing free block */
        } else {
            encode_block(nb, avail, 0);            /* too small to split */
        }

        return payload_of(nb);
    }

    return NULL;
}

void *allocator_malloc(size_t size)
{
    return alloc_core(size, ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    return alloc_core(size, alignment);
}

void allocator_free(void *ptr)
{
    if (ptr == NULL)
        return;

    unsigned char *b = block_of(ptr);
    if (b < g_start || b >= g_end)
        return;                       /* not one of our pointers */

    size_t bsz = block_size(b);

    /* Coalesce with the following block when it is free. */
    unsigned char *nxt = b + bsz;
    if (nxt < g_end && block_is_free(nxt))
        bsz += block_size(nxt);

    /* Find the predecessor by an implicit-list scan and coalesce. */
    unsigned char *prev = NULL;
    for (unsigned char *c = g_start; c < b; c += block_size(c))
        prev = c;

    if (prev != NULL && block_is_free(prev)) {
        encode_block(prev, block_size(prev) + bsz, 1);
        return;
    }

    encode_block(b, bsz, 1);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);

    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - (OVERHEAD + ALIGN))
        return NULL;                  /* keep the old block on overflow */

    unsigned char *b = block_of(ptr);
    size_t old_cap = block_size(b) - OVERHEAD;
    size_t bsz = block_size(b);
    size_t need = (new_size + OVERHEAD + (ALIGN - 1u)) & ~(ALIGN - 1u);
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;

    if (need <= bsz)
        return ptr;                   /* already large enough */

    /* Try to grow in place by absorbing the adjacent free block. */
    unsigned char *nxt = b + bsz;
    if (nxt < g_end && block_is_free(nxt)) {
        size_t combined = bsz + block_size(nxt);
        if (combined >= need) {
            size_t remainder = combined - need;
            if (remainder >= MIN_BLOCK) {
                encode_block(b, need, 0);
                encode_block(b + need, remainder, 1);
            } else {
                encode_block(b, combined, 0);
            }
            return ptr;               /* payload address and bytes unchanged */
        }
    }

    /* Otherwise relocate: allocate, copy the preserved prefix, free old. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;

    size_t copy = new_size < old_cap ? new_size : old_cap;
    memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
