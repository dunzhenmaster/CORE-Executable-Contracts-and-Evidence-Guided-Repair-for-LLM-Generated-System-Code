#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Simple free-list allocator over a caller-provided pool.
 * Bookkeeping lives in statics owned by this module; the pool is only
 * used for payload storage plus in-pool block headers. No system
 * allocator, no threads, no signals/atomics, no filesystem access.
 *
 * Layout: [header_t | payload]. Payload pointers are 16-byte aligned.
 */

typedef struct header {
    size_t size;            /* payload size in bytes */
    size_t magic;           /* integrity tag */
    struct header *next;    /* free-list link (only when free) */
    int free;
} header_t;

#define ALLOC_MAGIC ((size_t)0xA110CA7EDEADBEEFULL)

#define ALIGNMENT ((size_t)16)
#define HDR_SIZE  ((sizeof(header_t) + (ALIGNMENT - 1)) & ~(ALIGNMENT - 1))
#define ALIGN_UP(x) (((x) + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1))

static unsigned char *g_pool = 0;
static size_t g_pool_bytes = 0;
static size_t g_offset = 0;          /* bump offset into the pool */
static header_t *g_free_list = 0;    /* singly-linked list of free blocks */
static int g_initialized = 0;

static size_t block_total(size_t payload) {
    return HDR_SIZE + ALIGN_UP(payload);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_free_list = 0;
    g_initialized = (pool != 0);
    /* Skip leading bytes so payload pointers land on 16-byte
     * boundaries even if the caller's pool base is not aligned. */
    g_offset = ((uintptr_t)g_pool & (ALIGNMENT - 1))
                   ? (ALIGNMENT - ((uintptr_t)g_pool & (ALIGNMENT - 1)))
                   : 0;
    if (g_offset > g_pool_bytes)
        g_offset = g_pool_bytes;
}

static void *payload_of(header_t *h) {
    return (void *)((unsigned char *)h + HDR_SIZE);
}

static header_t *header_of(void *ptr) {
    return (header_t *)((unsigned char *)ptr - HDR_SIZE);
}

static void free_push(header_t *h) {
    h->free = 1;
    h->next = g_free_list;
    g_free_list = h;
}

static void *alloc_from_pool(size_t size) {
    size_t total = block_total(size);
    if (!g_initialized || total > g_pool_bytes - g_offset)
        return 0;
    header_t *h = (header_t *)(g_pool + g_offset);
    g_offset += total;
    h->size = size;
    h->magic = ALLOC_MAGIC;
    h->free = 0;
    h->next = 0;
    return payload_of(h);
}

static header_t *find_free(size_t total) {
    header_t **link = &g_free_list;
    while (*link) {
        header_t *h = *link;
        size_t avail = block_total(h->size);
        if (avail >= total) {
            /* Split off the remainder when it can hold a header plus
             * at least one minimum-size payload. */
            size_t min_block = HDR_SIZE + ALIGNMENT;
            if (avail >= total + min_block) {
                header_t *rem = (header_t *)((unsigned char *)h + total);
                rem->size = avail - total - HDR_SIZE;
                rem->magic = ALLOC_MAGIC;
                rem->next = 0;
                free_push(rem);
                h->size = total - HDR_SIZE;
            }
            *link = h->next;
            h->free = 0;
            h->next = 0;
            return h;
        }
        link = &h->next;
    }
    return 0;
}

void *allocator_malloc(size_t size) {
    if (size == 0 || !g_initialized)
        return 0;
    header_t *h = find_free(block_total(size));
    if (h)
        return payload_of(h);
    return alloc_from_pool(size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || !g_initialized)
        return 0;
    /* Reject non-power-of-two alignments. */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return 0;
    /* All payloads are 16-byte aligned by construction. */
    if (alignment <= ALIGNMENT)
        return allocator_malloc(size);
    /*
     * Larger alignment: over-allocate and carve a sub-block starting
     * at an aligned address inside the block we own. The sub-block's
     * header is relocated there so allocator_free still finds a valid
     * header via header_of().
     */
    size_t ask = size + alignment + HDR_SIZE;
    void *base = allocator_malloc(ask);
    if (!base)
        return 0;
    uintptr_t p = (uintptr_t)base;
    uintptr_t ap = (p + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
    if (ap == p)
        return base;
    header_t *old = header_of(base);
    header_t *h = (header_t *)(ap - HDR_SIZE);
    h->size = old->size - (ap - p) - HDR_SIZE;
    h->magic = ALLOC_MAGIC;
    h->free = 0;
    h->next = 0;
    return (void *)ap;
}

void allocator_free(void *ptr) {
    if (!ptr || !g_initialized)
        return;
    header_t *h = header_of(ptr);
    if (h->magic != ALLOC_MAGIC || h->free)
        return;
    free_push(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return 0;
    }
    if (!g_initialized)
        return 0;
    header_t *h = header_of(ptr);
    if (h->magic != ALLOC_MAGIC || h->free)
        return 0;
    if (h->size >= new_size)
        return ptr;
    void *n = allocator_malloc(new_size);
    if (!n)
        return 0;
    memcpy(n, ptr, h->size);
    allocator_free(ptr);
    return n;
}
