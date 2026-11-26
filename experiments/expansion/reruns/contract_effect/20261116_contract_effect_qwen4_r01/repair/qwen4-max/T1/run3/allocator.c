#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define MAX_BLOCKS 8192u
#define MIN_ALIGN ((size_t)sizeof(void *))

typedef struct {
    size_t off;  /* byte offset of user pointer within the pool */
    size_t size; /* usable bytes [off, off + size) */
} Block;

/* Blocks kept sorted by off; free space is the gaps between them, so
   adjacent freed regions coalesce implicitly. */
static Block g_blocks[MAX_BLOCKS];
static size_t g_count;
static unsigned char *g_pool;
static size_t g_pool_bytes;

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool ? pool_bytes : 0;
    g_count = 0;
}

static int valid_alignment(size_t alignment) {
    return alignment >= MIN_ALIGN &&
           (alignment % MIN_ALIGN) == 0 &&
           (alignment & (alignment - 1)) == 0;
}

static void *alloc_impl(size_t alignment, size_t size) {
    if (!g_pool || size == 0 || size > g_pool_bytes)
        return NULL;
    if (!valid_alignment(alignment))
        return NULL;
    if (g_count >= MAX_BLOCKS)
        return NULL;

    size_t prev_end = 0;
    for (size_t i = 0; i <= g_count; i++) {
        size_t gap_start = prev_end;
        size_t gap_end = (i < g_count) ? g_blocks[i].off : g_pool_bytes;

        /* Alignment applies to the absolute address, not the pool offset:
           the caller-provided pool base may itself be unaligned. */
        size_t rem = ((uintptr_t)g_pool + gap_start) % alignment;
        size_t pad = rem ? alignment - rem : 0;
        if (pad <= gap_end - gap_start) {
            size_t cand = gap_start + pad;
            if (size <= gap_end - cand) {
                memmove(&g_blocks[i + 1], &g_blocks[i],
                        (g_count - i) * sizeof(Block));
                g_blocks[i].off = cand;
                g_blocks[i].size = size;
                g_count++;
                return g_pool + cand;
            }
        }
        if (i < g_count)
            prev_end = g_blocks[i].off + g_blocks[i].size;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_impl(MIN_ALIGN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    return alloc_impl(alignment, size);
}

/* Returns index of live block whose user pointer is ptr, or -1. */
static long find_block(const void *ptr) {
    const unsigned char *p = (const unsigned char *)ptr;
    if (!g_pool || p < g_pool)
        return -1;
    size_t off = (size_t)(p - g_pool);
    if (off >= g_pool_bytes)
        return -1;
    size_t lo = 0, hi = g_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_blocks[mid].off == off)
            return (long)mid;
        if (g_blocks[mid].off < off)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -1;
}

static void remove_block(size_t idx) {
    memmove(&g_blocks[idx], &g_blocks[idx + 1],
            (g_count - idx - 1) * sizeof(Block));
    g_count--;
}

void allocator_free(void *ptr) {
    if (!ptr)
        return;
    long idx = find_block(ptr);
    if (idx >= 0)
        remove_block((size_t)idx);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    long idx = find_block(ptr);
    if (idx < 0)
        return NULL;
    size_t i = (size_t)idx;
    size_t old_size = g_blocks[i].size;

    if (new_size <= old_size) {
        g_blocks[i].size = new_size;
        return ptr;
    }

    size_t limit = (i + 1 < g_count) ? g_blocks[i + 1].off : g_pool_bytes;
    if (new_size <= limit - g_blocks[i].off) {
        g_blocks[i].size = new_size;
        return ptr;
    }

    void *fresh = allocator_malloc(new_size);
    if (!fresh)
        return NULL;
    memcpy(fresh, ptr, old_size);
    /* malloc may have inserted before i, shifting the old entry */
    remove_block((size_t)find_block(ptr));
    return fresh;
}