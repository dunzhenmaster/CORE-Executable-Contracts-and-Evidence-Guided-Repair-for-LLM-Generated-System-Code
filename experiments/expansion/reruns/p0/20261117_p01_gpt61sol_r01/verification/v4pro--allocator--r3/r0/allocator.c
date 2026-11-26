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
 *   [raw payload pointer][ALIGNED_TAG][aligned payload]
 *
 * which lets free()/realloc() recognise aligned blocks and recover the
 * real block header.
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
        size_t       alignment; /* nonzero for aligned allocations */
    } s;
    max_align_t a; /* force size/alignment to the strictest alignment */
};

#define HEADER_SIZE (sizeof(BlockHeader))
#define ALIGN       (_Alignof(max_align_t))
#define MAGIC       ((uintptr_t)0xA110CA7EDEADBEEFull)
#define FREE_MAGIC  ((uintptr_t)0xF4EEF4EEF4EEF4EEull)
#define ALIGNED_TAG ((uintptr_t)0xA7A7A7A7A7A7A7A7ull)
#define MIN_PAYLOAD 16u

/* Fixed statics owned by the allocator. */
static unsigned char *g_pool;      /* usable start of the pool */
static size_t          g_pool_size;/* usable bytes in the pool */
static BlockHeader    *g_free_list;/* address-sorted free list */

static void header_init(BlockHeader *b, size_t size)
{
    memset(b, 0, HEADER_SIZE);
    b->s.next = NULL;
    b->s.size = size;
    b->s.magic = FREE_MAGIC;
}

/* Is h a plausible live header inside our pool? */
static int header_valid(const BlockHeader *h)
{
    uintptr_t u = (uintptr_t)h;
    uintptr_t base = (uintptr_t)g_pool;
    size_t offset;
    if (h == NULL || g_pool == NULL || g_pool_size < HEADER_SIZE)
        return 0;
    if (u < base || u - base > g_pool_size - HEADER_SIZE)
        return 0;
    if ((u & (ALIGN - 1)) != 0)
        return 0;
    offset = (size_t)(u - base);
    return h->s.magic == MAGIC &&
           h->s.size <= g_pool_size - offset - HEADER_SIZE;
}

/* Recover the block header for a pointer we returned earlier. */
static BlockHeader *find_header(void *ptr)
{
    uintptr_t u = (uintptr_t)ptr;
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t tag;
    BlockHeader *h;
    void *raw;
    size_t offset;

    if (ptr == NULL || g_pool == NULL || u < base ||
        u - base < HEADER_SIZE || u - base >= g_pool_size)
        return NULL;

    h = (BlockHeader *)(u - HEADER_SIZE);
    if (header_valid(h) && h->s.alignment == 0)
        return h;

    /* The recorded raw value is a payload pointer, not a header. */
    memcpy(&tag, (unsigned char *)ptr - sizeof(tag), sizeof(tag));
    if (tag != ALIGNED_TAG)
        return NULL;
    memcpy(&raw, (unsigned char *)ptr - 2 * sizeof(uintptr_t), sizeof(raw));
    if ((uintptr_t)raw < base || (uintptr_t)raw - base < HEADER_SIZE ||
        (uintptr_t)raw >= u)
        return NULL;
    h = (BlockHeader *)((uintptr_t)raw - HEADER_SIZE);
    if (!header_valid(h) || h->s.alignment == 0)
        return NULL;
    offset = (size_t)(u - (uintptr_t)raw);
    if (offset < 2 * sizeof(uintptr_t) || offset >= h->s.size ||
        offset - 2 * sizeof(uintptr_t) >= h->s.alignment ||
        (u & (h->s.alignment - 1)) != 0)
        return NULL;
    return h;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p;
    size_t loss;

    g_pool = NULL;
    g_pool_size = 0;
    g_free_list = NULL;
    if (pool == NULL || pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;

    /* Align the usable pool start up to ALIGN; drop unusable head. */
    p = (uintptr_t)pool;
    loss = (size_t)((ALIGN - (p & (ALIGN - 1))) & (ALIGN - 1));
    if (loss >= pool_bytes)
        return;
    g_pool = (unsigned char *)pool + loss;
    g_pool_size = pool_bytes - loss;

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
            b->s.magic = MAGIC;
            b->s.alignment = 0;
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

    if (size == 0)
        return NULL;
    /* Alignment need not cover both metadata words: they fit in the
     * separately reserved prefix. */
    if (alignment < sizeof(void *))
        return NULL;
    if ((alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment > g_pool_size)
        return NULL;
    if (size > SIZE_MAX - alignment)
        return NULL;
    if (size + alignment > SIZE_MAX - (2 * sizeof(uintptr_t) - 1))
        return NULL;
    total = size + alignment + 2 * sizeof(uintptr_t) - 1;

    raw = allocator_malloc(total);
    if (raw == NULL)
        return NULL;

    u = (uintptr_t)raw;
    off = ((u + 2 * sizeof(uintptr_t) + (alignment - 1)) &
           ~(uintptr_t)(alignment - 1)) - u;
    aligned = (unsigned char *)raw + off;

    /* Record [raw][TAG] immediately before the aligned payload. */
    ((BlockHeader *)((unsigned char *)raw - HEADER_SIZE))->s.alignment = alignment;
    memcpy(aligned - 2 * sizeof(uintptr_t), &raw, sizeof(raw));
    *(uintptr_t *)(aligned - sizeof(uintptr_t)) = ALIGNED_TAG;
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
    h->s.magic = FREE_MAGIC;
    h->s.alignment = 0;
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
        cur->s.magic = 0;
        cur = cur->s.next;
    }

    /* Coalesce with the predecessor, or link h into the list. */
    if (prev != NULL &&
        (unsigned char *)prev + HEADER_SIZE + prev->s.size ==
            (unsigned char *)h) {
        prev->s.size += HEADER_SIZE + h->s.size;
        prev->s.next = cur;
        h->s.magic = 0;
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
    size_t usable;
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

    usable = h->s.size -
             (size_t)((unsigned char *)ptr -
                      ((unsigned char *)h + HEADER_SIZE));
    if (new_size <= usable)
        return ptr; /* fits already */

    n = h->s.alignment != 0
            ? allocator_aligned_alloc(h->s.alignment, new_size)
            : allocator_malloc(new_size);
    if (n == NULL)
        return NULL; /* old block untouched */
    memcpy(n, ptr, usable);
    allocator_free(ptr);
    return n;
}
