/*
 * allocator.c - a small self-contained fixed-pool allocator.
 *
 * Bookkeeping rules (per contract):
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
 * that adjacent free blocks can be coalesced on free().  A header is
 * only a valid block header while its magic says "used"; headers that
 * are merged away are invalidated, so stale/double frees are harmless
 * no-ops instead of corrupting the free list.
 *
 * An aligned allocation carves exactly the bytes it needs out of one
 * free block and writes, in the words immediately preceding the aligned
 * payload:
 *
 *   [block pointer][ALIGNED_TAG][aligned payload]
 *
 * which lets free()/realloc() recognise aligned blocks and recover the
 * real block header.  The sixteen tag bytes are the only padding cost
 * before the aligned address (plus the alignment adjustment itself).
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef union BlockHeader BlockHeader;

union BlockHeader {
    struct {
        BlockHeader *next;  /* next block in the free list (when free) */
        size_t       size;  /* usable payload bytes */
        uintptr_t    magic; /* validity/state tag */
    } s;
    max_align_t a; /* force size/alignment to the strictest alignment */
};

#define HEADER_SIZE (sizeof(BlockHeader))
#define ALIGN       (_Alignof(max_align_t))
#define MAGIC       ((uintptr_t)0xA110CA7EDEADBEEFull)  /* live block */
#define FREE_MAGIC  ((uintptr_t)0xF2EEF2EEF2EEF2EEull)  /* free block */
#define ALIGNED_TAG ((uintptr_t)0xA7A7A7A7A7A7A7A7ull)
#define MIN_PAYLOAD 16u

/* Fixed statics owned by the allocator. */
static unsigned char *g_pool;      /* usable start of the pool */
static size_t          g_pool_size;/* usable bytes in the pool */
static BlockHeader    *g_free_list;/* address-sorted free list */

static size_t round_up(size_t v)
{
    return (v + (ALIGN - 1)) & ~(size_t)(ALIGN - 1);
}

static void header_init_free(BlockHeader *b, size_t size)
{
    memset(b, 0, HEADER_SIZE);
    b->s.next = NULL;
    b->s.size = size;
    b->s.magic = FREE_MAGIC;
}

static void header_mark_used(BlockHeader *b)
{
    b->s.magic = MAGIC;
}

static void header_mark_free(BlockHeader *b)
{
    b->s.magic = FREE_MAGIC;
}

/* A block that has been merged into a neighbour must never look like a
 * live block again, otherwise a stale/double free could re-insert it. */
static void header_invalidate(BlockHeader *b)
{
    b->s.magic = 0;
}

/* Is h a live block header that lies wholly inside our pool? */
static int header_used_valid(const BlockHeader *h)
{
    uintptr_t u = (uintptr_t)h;
    uintptr_t base = (uintptr_t)g_pool;
    size_t off;

    if (h == NULL || g_pool == NULL || g_pool_size < HEADER_SIZE)
        return 0;
    if (u < base)
        return 0;
    off = (size_t)(u - base);
    if (off >= g_pool_size || g_pool_size - off < HEADER_SIZE)
        return 0;
    if ((off & (ALIGN - 1)) != 0)
        return 0;
    if (h->s.magic != MAGIC)
        return 0;
    if (h->s.size < MIN_PAYLOAD)
        return 0;
    if (h->s.size > g_pool_size - off - HEADER_SIZE)
        return 0;
    return 1;
}

/* Recover the block header for a pointer we returned earlier. */
static BlockHeader *find_header(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    uintptr_t u, base;
    BlockHeader *h;

    if (p == NULL || g_pool == NULL || g_pool_size < HEADER_SIZE)
        return NULL;
    base = (uintptr_t)g_pool;
    u = (uintptr_t)p;
    if (u < base + HEADER_SIZE || u - base >= g_pool_size)
        return NULL;

    /* Aligned allocation? Tag sits right before the payload. */
    if (u - base >= 2 * sizeof(uintptr_t)) {
        uintptr_t tag;
        memcpy(&tag, p - sizeof(uintptr_t), sizeof(tag));
        if (tag == ALIGNED_TAG) {
            BlockHeader *raw;
            memcpy(&raw, p - 2 * sizeof(uintptr_t), sizeof(raw));
            if (header_used_valid(raw))
                return raw;
        }
    }

    /* Plain allocation: header sits right before the payload. */
    h = (BlockHeader *)(p - HEADER_SIZE);
    return header_used_valid(h) ? h : NULL;
}

/* Unlink b (whose predecessor in the free list is prev) and hand it out
 * with exactly `need` usable bytes, splitting off the tail if it is
 * large enough to become a free block of its own. */
static BlockHeader *take_block(BlockHeader *prev, BlockHeader *b, size_t need)
{
    BlockHeader *next = b->s.next;

    if (b->s.size - need >= HEADER_SIZE + MIN_PAYLOAD) {
        BlockHeader *rest = (BlockHeader *)((unsigned char *)b +
                                            HEADER_SIZE + need);
        header_init_free(rest, b->s.size - need - HEADER_SIZE);
        rest->s.next = next;
        if (prev != NULL)
            prev->s.next = rest;
        else
            g_free_list = rest;
        b->s.size = need;
    } else {
        if (prev != NULL)
            prev->s.next = next;
        else
            g_free_list = next;
    }
    b->s.next = NULL;
    header_mark_used(b);
    return b;
}

/* Round p up to a multiple of alignment; return 0 on overflow. */
static int align_up_ptr(uintptr_t p, size_t alignment, uintptr_t *out)
{
    uintptr_t a = (uintptr_t)alignment;
    uintptr_t rem = p & (a - 1);
    uintptr_t pad = (rem != 0) ? a - rem : 0;

    if (pad > UINTPTR_MAX - p)
        return 0;
    *out = p + pad;
    return 1;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p;
    size_t loss;

    g_pool = NULL;
    g_pool_size = 0;
    g_free_list = NULL;
    if (pool == NULL || pool_bytes == 0)
        return;

    /* Align the usable pool start up to ALIGN; drop unusable head. */
    p = (uintptr_t)pool;
    loss = (size_t)((ALIGN - (p & (ALIGN - 1))) & (ALIGN - 1));
    if (loss >= pool_bytes)
        return;
    g_pool = (unsigned char *)(p + loss);
    g_pool_size = pool_bytes - loss;

    if (g_pool_size >= HEADER_SIZE + MIN_PAYLOAD) {
        BlockHeader *b = (BlockHeader *)g_pool;
        header_init_free(b, g_pool_size - HEADER_SIZE);
        g_free_list = b;
    }
}

void *allocator_malloc(size_t size)
{
    BlockHeader *prev, *b;
    size_t need;

    if (size == 0 || g_free_list == NULL)
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    need = round_up(size);

    prev = NULL;
    for (b = g_free_list; b != NULL; prev = b, b = b->s.next) {
        if (b->s.size >= need) {
            b = take_block(prev, b, need);
            return (unsigned char *)b + HEADER_SIZE;
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    BlockHeader *prev, *b;
    uintptr_t pb, x, a;
    size_t off, need;

    if (size == 0)
        return NULL;
    /* Must be a power of two and a multiple of sizeof(void*). */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment > SIZE_MAX - 2 * sizeof(uintptr_t))
        return NULL;
    if (size > SIZE_MAX - alignment - 2 * sizeof(uintptr_t))
        return NULL;

    prev = NULL;
    for (b = g_free_list; b != NULL; prev = b, b = b->s.next) {
        pb = (uintptr_t)b + HEADER_SIZE;
        if (pb > UINTPTR_MAX - 2 * sizeof(uintptr_t))
            return NULL;
        x = pb + 2 * sizeof(uintptr_t);
        if (!align_up_ptr(x, alignment, &a))
            return NULL;
        off = (size_t)(a - pb);
        /* Keep size + off and round_up() from wrapping. */
        if (size > SIZE_MAX - off)
            return NULL;
        if (size + off > SIZE_MAX - (ALIGN - 1))
            return NULL;
        need = round_up(size + off);
        if (need <= b->s.size) {
            void *raw;
            uintptr_t tag = ALIGNED_TAG;

            b = take_block(prev, b, need);
            raw = b;
            memcpy((void *)(a - 2 * sizeof(uintptr_t)), &raw, sizeof(raw));
            memcpy((void *)(a - sizeof(uintptr_t)), &tag, sizeof(tag));
            return (void *)a;
        }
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
        header_invalidate(cur);
        cur = cur->s.next;
    }

    /* Coalesce with the predecessor, or link h into the list. */
    if (prev != NULL &&
        (unsigned char *)prev + HEADER_SIZE + prev->s.size ==
            (unsigned char *)h) {
        prev->s.size += HEADER_SIZE + h->s.size;
        prev->s.next = cur; /* skip over h and any merged successor */
        header_invalidate(h);
    } else {
        h->s.next = cur;
        if (prev != NULL)
            prev->s.next = h;
        else
            g_free_list = h;
        header_mark_free(h);
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    BlockHeader *h;
    size_t off, usable;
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

    off = (size_t)((unsigned char *)ptr - ((unsigned char *)h + HEADER_SIZE));
    if (off > h->s.size)
        return NULL;
    usable = h->s.size - off;
    if (new_size <= usable)
        return ptr; /* fits already */

    n = allocator_malloc(new_size);
    if (n == NULL)
        return NULL; /* old block untouched */
    memcpy(n, ptr, usable);
    allocator_free(ptr);
    return n;
}
