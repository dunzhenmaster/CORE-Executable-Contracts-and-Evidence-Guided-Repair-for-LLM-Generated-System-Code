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
 *   [block header ptr][ALIGNED_TAG][aligned payload]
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

static void header_init(BlockHeader *b, size_t size, uintptr_t magic)
{
    memset(b, 0, HEADER_SIZE);
    b->s.next = NULL;
    b->s.size = size;
    b->s.magic = magic;
}

/* Is h a plausible live header inside our pool? */
static int header_valid(const BlockHeader *h)
{
    uintptr_t u = (uintptr_t)h;
    uintptr_t end;

    if (h == NULL || g_pool == NULL)
        return 0;
    end = (uintptr_t)g_pool + g_pool_size;
    if (u < (uintptr_t)g_pool || u > end)
        return 0;
    if ((size_t)(end - u) < HEADER_SIZE)
        return 0; /* header would not fit inside the pool */
    if ((u & (ALIGN - 1)) != 0)
        return 0;
    if (h->s.magic != MAGIC)
        return 0; /* free blocks (and garbage) are not live headers */
    if (h->s.size > (size_t)(end - u) - HEADER_SIZE)
        return 0; /* block would extend past the pool */
    return 1;
}

/* Recover the block header for a pointer we returned earlier. */
static BlockHeader *find_header(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    uintptr_t u, end;

    if (ptr == NULL || g_pool == NULL || g_pool_size < HEADER_SIZE)
        return NULL;

    u = (uintptr_t)p;
    end = (uintptr_t)g_pool + g_pool_size;
    /* Every payload we hand out starts at least HEADER_SIZE bytes into
     * the pool and lies strictly inside it.  Check that before touching
     * any bytes in front of the pointer. */
    if (u < (uintptr_t)g_pool + HEADER_SIZE || u >= end)
        return NULL;

    /* Aligned allocation? The block header pointer and the tag sit right
     * before the payload. */
    if (u - (uintptr_t)g_pool >= HEADER_SIZE + 2 * sizeof(uintptr_t)) {
        uintptr_t tag;
        memcpy(&tag, p - sizeof(uintptr_t), sizeof(tag));
        if (tag == ALIGNED_TAG) {
            BlockHeader *h;
            uintptr_t off;
            memcpy(&h, p - 2 * sizeof(uintptr_t), sizeof(h));
            if (header_valid(h)) {
                off = u - ((uintptr_t)h + HEADER_SIZE);
                if (off >= 2 * sizeof(uintptr_t) && off < h->s.size)
                    return h;
            }
        }
    }

    /* Plain allocation: header sits right before the payload. */
    if (u - (uintptr_t)g_pool >= HEADER_SIZE) {
        BlockHeader *h = (BlockHeader *)(p - HEADER_SIZE);
        if (header_valid(h))
            return h;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t p;
    size_t loss;

    g_pool = (unsigned char *)pool;
    g_pool_size = pool_bytes;
    g_free_list = NULL;

    if (pool == NULL || pool_bytes == 0) {
        g_pool = NULL;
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
        header_init(b, g_pool_size - HEADER_SIZE, FREE_MAGIC);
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
                header_init(rest, b->s.size - need - HEADER_SIZE, FREE_MAGIC);
                rest->s.next = b->s.next;
                if (prev != NULL)
                    prev->s.next = rest;
                else
                    g_free_list = rest;
                b->s.size = need;
            }
            b->s.magic = MAGIC;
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
    BlockHeader *base;
    uintptr_t tag = ALIGNED_TAG;
    size_t total;

    if (size == 0)
        return NULL;
    /* Must be a nonzero power of two.  The two words of bookkeeping in
     * front of the aligned payload always fit: the payload is placed at
     * least 2 * sizeof(uintptr_t) bytes into the underlying block. */
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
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

    /* Record [block header][TAG] immediately before the aligned payload.
     * Storing the header (not the payload address) is what free() and
     * realloc() need in order to recover the block bookkeeping. */
    base = (BlockHeader *)((unsigned char *)raw - HEADER_SIZE);
    memcpy(aligned - 2 * sizeof(uintptr_t), &base, sizeof(base));
    memcpy(aligned - sizeof(uintptr_t), &tag, sizeof(tag));
    return aligned;
}

void allocator_free(void *ptr)
{
    BlockHeader *h, *prev, *cur;

    if (ptr == NULL)
        return;
    h = find_header(ptr);
    if (h == NULL)
        return; /* not a live pointer this allocator returned */

    /* Mark the block free before it enters the free list, so a repeated
     * free of the same pointer is recognised and ignored. */
    h->s.magic = FREE_MAGIC;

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
        /* prev must skip every block absorbed into the merged region,
         * including a successor that was just coalesced into h. */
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

    n = allocator_malloc(new_size);
    if (n == NULL)
        return NULL; /* old block untouched */
    memcpy(n, ptr, usable);
    allocator_free(ptr);
    return n;
}
