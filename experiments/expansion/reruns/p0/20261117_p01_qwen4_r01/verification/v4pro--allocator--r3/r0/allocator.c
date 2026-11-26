/*
 * allocator.c - a small self-contained pool allocator.
 *
 * Bookkeeping rules (per SPEC):
 *  - no system allocator, no threads, no signals/atomics,
 *  - all metadata lives either inside the caller-provided pool
 *    (as per-block headers) or in the fixed statics below.
 *
 * Layout of a block inside the pool:
 *
 *   +----------------+---------------------------+
 *   | BlockHeader    | payload (size bytes)      |
 *   +----------------+---------------------------+
 *
 * Free blocks live in a singly linked list kept sorted by address so
 * that adjacent free blocks can be coalesced on free().
 *
 * aligned_alloc() over-allocates inside a normal block and writes, in
 * the words immediately preceding the aligned payload:
 *
 *   [raw block header pointer][requested alignment][ALIGNED_TAG][payload]
 *
 * which lets free()/realloc() recognise aligned blocks, recover the
 * real block header and preserve the requested alignment on growth.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef union BlockHeader BlockHeader;

union BlockHeader {
    struct {
        BlockHeader *next;  /* next block in the free list (when free) */
        size_t       size;  /* usable payload bytes */
        uintptr_t    magic; /* validity tag */
    } s;
    max_align_t a; /* force size/alignment to the strictest alignment */
};

#define HEADER_SIZE (sizeof(BlockHeader))
#define ALIGN       (_Alignof(max_align_t))
#define MAGIC       ((uintptr_t)0xA110CA7EDEADBEEFull)
#define ALIGNED_TAG ((uintptr_t)0xA7A7A7A7A7A7A7A7ull)
#define MIN_PAYLOAD 16u
#define ALIGNED_META (3 * sizeof(uintptr_t)) /* [header][alignment][TAG] */

/* Fixed statics owned by the allocator. */
static unsigned char *g_pool;      /* usable start of the pool */
static size_t          g_pool_size;/* usable bytes in the pool */
static BlockHeader    *g_free_list;/* address-sorted free list */

static void header_init(BlockHeader *b, size_t size)
{
    memset(b, 0, HEADER_SIZE);
    b->s.next = NULL;
    b->s.size = size;
    b->s.magic = MAGIC;
}

/* Is h a plausible live header inside our pool? */
static int header_valid(const BlockHeader *h)
{
    uintptr_t u = (uintptr_t)h;
    if (h == NULL)
        return 0;
    if (u < (uintptr_t)g_pool || u >= (uintptr_t)g_pool + g_pool_size)
        return 0;
    if ((u & (ALIGN - 1)) != 0)
        return 0;
    return h->s.magic == MAGIC && h->s.size <= g_pool_size;
}

/* Recover the block header for a pointer we returned earlier. */
static BlockHeader *find_header(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    BlockHeader *h;

    if (ptr == NULL || g_pool == NULL)
        return NULL;
    /* Any pointer we returned lies strictly inside the usable pool,
     * with at least one header in front of it. */
    if (p < g_pool + HEADER_SIZE || p >= g_pool + g_pool_size)
        return NULL;

    /* Aligned allocation? Tag sits right before the payload. */
    if (p - ALIGNED_META >= g_pool) {
        uintptr_t tag;
        memcpy(&tag, p - sizeof(uintptr_t), sizeof(tag));
        if (tag == ALIGNED_TAG) {
            BlockHeader *raw;
            memcpy(&raw, p - ALIGNED_META, sizeof(raw));
            if (header_valid(raw) &&
                (unsigned char *)raw + HEADER_SIZE + ALIGNED_META <= p &&
                p < (unsigned char *)raw + HEADER_SIZE + raw->s.size)
                return raw;
        }
    }

    /* Plain allocation: header sits right before the payload. */
    h = (BlockHeader *)(p - HEADER_SIZE);
    return header_valid(h) ? h : NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p;
    size_t loss;

    g_pool = (unsigned char *)pool;
    g_pool_size = pool_bytes;
    g_free_list = NULL;

    if (pool == NULL) {
        g_pool_size = 0;
        return;
    }

    /* Align the usable pool start up to ALIGN; drop unusable head. */
    p = (uintptr_t)g_pool;
    loss = (size_t)(((p + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1)) - p);
    if (loss >= g_pool_size) {
        g_pool_size = 0;
        return;
    }
    g_pool += loss;
    g_pool_size -= loss;

    if (g_pool_size >= HEADER_SIZE + MIN_PAYLOAD) {
        BlockHeader *b = (BlockHeader *)g_pool;
        header_init(b, g_pool_size - HEADER_SIZE);
        g_free_list = b;
    }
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
    need = (size + (ALIGN - 1)) & ~(size_t)(ALIGN - 1);

    b = g_free_list;
    while (b != NULL) {
        if (b->s.size >= need) {
            /* Unlink b from the free list. */
            if (prev != NULL)
                prev->s.next = b->s.next;
            else
                g_free_list = b->s.next;

            /* Split the tail off if it can still hold a block. */
            if (b->s.size - need >= HEADER_SIZE + MIN_PAYLOAD) {
                BlockHeader *rest = (BlockHeader *)((unsigned char *)b +
                                                    HEADER_SIZE + need);
                header_init(rest, b->s.size - need - HEADER_SIZE);
                rest->s.next = b->s.next;
                if (prev != NULL)
                    prev->s.next = rest;
                else
                    g_free_list = rest;
                b->s.size = need;
            }
            b->s.next = NULL;
            return (unsigned char *)b + HEADER_SIZE;
        }
        prev = b;
        b = b->s.next;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    unsigned char *aligned;
    uintptr_t u, off;
    void *raw;
    size_t total;

    if (size == 0 || alignment == 0)
        return NULL;
    /* Alignment must be a power of two. Small alignments are fine:
     * the metadata in front of the payload is placed independently of
     * the requested alignment. */
    if ((alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment > g_pool_size)
        return NULL;
    if (size > SIZE_MAX - alignment)
        return NULL;
    if (size + alignment > SIZE_MAX - (ALIGNED_META - 1))
        return NULL;
    total = size + alignment + ALIGNED_META - 1;

    raw = allocator_malloc(total);
    if (raw == NULL)
        return NULL;

    u = (uintptr_t)raw;
    off = ((u + ALIGNED_META + (alignment - 1)) &
           ~(uintptr_t)(alignment - 1)) - u;
    aligned = (unsigned char *)raw + off;

    /* Record [header][alignment][TAG] immediately before the payload.
     * The header pointer (not the payload pointer) is what find_header
     * needs to recover the block. */
    {
        BlockHeader *h = (BlockHeader *)((unsigned char *)raw - HEADER_SIZE);
        uintptr_t tag = ALIGNED_TAG;
        memcpy(aligned - ALIGNED_META, &h, sizeof(h));
        memcpy(aligned - 2 * sizeof(uintptr_t), &alignment, sizeof(alignment));
        memcpy(aligned - sizeof(uintptr_t), &tag, sizeof(tag));
    }
    return aligned;
}

void allocator_free(void *ptr)
{
    BlockHeader *h, *prev, *cur;

    if (ptr == NULL)
        return;
    h = find_header(ptr);
    if (h == NULL)
        return; /* not a pointer this allocator returned */

    /* Insert h into the address-sorted free list, coalescing. */
    prev = NULL;
    cur = g_free_list;
    while (cur != NULL && (uintptr_t)cur < (uintptr_t)h) {
        prev = cur;
        cur = cur->s.next;
    }

    /* Coalesce with the successor. */
    if (cur != NULL &&
        (unsigned char *)h + HEADER_SIZE + h->s.size == (unsigned char *)cur) {
        h->s.size += HEADER_SIZE + cur->s.size;
        cur = cur->s.next;
    }

    /* Coalesce with the predecessor, or link h into the list. */
    if (prev != NULL &&
        (unsigned char *)prev + HEADER_SIZE + prev->s.size ==
            (unsigned char *)h) {
        prev->s.size += HEADER_SIZE + h->s.size;
        /* h (and possibly the old successor) were absorbed into prev;
         * prev must now skip straight to the surviving successor. */
        prev->s.next = cur;
    } else {
        h->s.next = cur;
        if (prev != NULL)
            prev->s.next = h;
        else
            g_free_list = h;
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    BlockHeader *h;
    size_t usable, offset;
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

    offset = (size_t)((unsigned char *)ptr -
                      ((unsigned char *)h + HEADER_SIZE));
    usable = h->s.size - offset;
    if (new_size <= usable)
        return ptr; /* fits already */

    if (offset != 0) {
        /* Aligned block: grow into a new aligned block so the
         * alignment contract survives the reallocation. */
        size_t alignment;
        memcpy(&alignment, (unsigned char *)ptr - 2 * sizeof(uintptr_t),
               sizeof(alignment));
        n = allocator_aligned_alloc(alignment, new_size);
    } else {
        n = allocator_malloc(new_size);
    }
    if (n == NULL)
        return NULL; /* old block untouched */
    memcpy(n, ptr, usable);
    allocator_free(ptr);
    return n;
}
