#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-table allocator.
 *
 * All bookkeeping lives in a fixed-size static descriptor table; the pool
 * itself is used only for user payload bytes. Each descriptor tracks one
 * contiguous region of the pool. Adjacent free regions are coalesced on
 * every free, so combined contiguous space can satisfy a larger request.
 */

#define MAX_BLOCKS 8192

typedef struct {
    uintptr_t start; /* first byte of the region (inclusive) */
    uintptr_t end;   /* one past the last byte of the region */
    int is_free;
} block_t;

static block_t g_blocks[MAX_BLOCKS];
static size_t g_count; /* number of valid descriptors */

static uintptr_t align_up_uintptr(uintptr_t v, size_t a) {
    return (v + (uintptr_t)(a - 1)) & ~(uintptr_t)(a - 1);
}

static int is_pow2(size_t v) {
    return v != 0 && (v & (v - 1)) == 0;
}

/* Remove descriptor at index i by shifting the tail down. */
static void remove_block(size_t i) {
    if (i + 1 < g_count) {
        memmove(&g_blocks[i], &g_blocks[i + 1],
                (g_count - i - 1) * sizeof(g_blocks[0]));
    }
    g_count--;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_count = 0;
    if (pool == NULL || pool_bytes == 0) {
        return;
    }
    uintptr_t lo = (uintptr_t)pool;
    uintptr_t hi = lo + (uintptr_t)pool_bytes;
    /* Trim the front so region starts satisfy at least 8-byte alignment. */
    lo = align_up_uintptr(lo, sizeof(void *));
    if (lo >= hi) {
        return;
    }
    g_blocks[0].start = lo;
    g_blocks[0].end = hi;
    g_blocks[0].is_free = 1;
    g_count = 1;
}

/*
 * Allocate `size` bytes with the given alignment from the free list.
 * Returns NULL if it cannot be satisfied without touching other blocks.
 */
static void *alloc_internal(size_t alignment, size_t size) {
    if (size == 0) {
        return NULL;
    }
    /* Guard against overflow when computing region extents. */
    if (size > (size_t)-1 - alignment) {
        return NULL;
    }
    for (size_t i = 0; i < g_count; i++) {
        if (!g_blocks[i].is_free) {
            continue;
        }
        uintptr_t s = g_blocks[i].start;
        uintptr_t e = g_blocks[i].end;
        uintptr_t p = align_up_uintptr(s, alignment);
        if (p < s || p + (uintptr_t)size > e || p + (uintptr_t)size < p) {
            continue;
        }

        /* We will consume [p, p+size); leftovers become free blocks. */
        size_t front = (p != s) ? 1 : 0;
        size_t back = (p + (uintptr_t)size != e) ? 1 : 0;
        if (g_count + front + back > MAX_BLOCKS) {
            continue; /* table full: try another region */
        }

        if (front) {
            /* Shift to make room, insert front free block. */
            memmove(&g_blocks[i + 1], &g_blocks[i],
                    (g_count - i) * sizeof(g_blocks[0]));
            g_blocks[i].start = s;
            g_blocks[i].end = p;
            g_blocks[i].is_free = 1;
            g_count++;
            i++; /* used block now at i */
        }
        if (back) {
            memmove(&g_blocks[i + 2], &g_blocks[i + 1],
                    (g_count - i - 1) * sizeof(g_blocks[0]));
            g_blocks[i + 1].start = p + (uintptr_t)size;
            g_blocks[i + 1].end = e;
            g_blocks[i + 1].is_free = 1;
            g_count++;
        }
        g_blocks[i].start = p;
        g_blocks[i].end = p + (uintptr_t)size;
        g_blocks[i].is_free = 0;
        return (void *)p;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_internal(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!is_pow2(alignment)) {
        return NULL;
    }
    if (alignment % sizeof(void *) != 0) {
        return NULL;
    }
    return alloc_internal(alignment, size);
}

/* Merge the free block at index i with any adjacent free blocks. */
static void coalesce(size_t i) {
    for (;;) {
        int merged = 0;
        for (size_t j = 0; j < g_count; j++) {
            if (j == i || !g_blocks[j].is_free) {
                continue;
            }
            /* j sits directly before i */
            if (g_blocks[j].end == g_blocks[i].start) {
                g_blocks[i].start = g_blocks[j].start;
                remove_block(j);
                if (j < i) {
                    i--;
                }
                merged = 1;
                break;
            }
            /* j sits directly after i */
            if (g_blocks[j].start == g_blocks[i].end) {
                g_blocks[i].end = g_blocks[j].end;
                remove_block(j);
                if (j < i) {
                    i--;
                }
                merged = 1;
                break;
            }
        }
        if (!merged) {
            return;
        }
    }
}

void allocator_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }
    uintptr_t p = (uintptr_t)ptr;
    for (size_t i = 0; i < g_count; i++) {
        if (!g_blocks[i].is_free && g_blocks[i].start == p) {
            g_blocks[i].is_free = 1;
            coalesce(i);
            return;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    uintptr_t p = (uintptr_t)ptr;
    for (size_t i = 0; i < g_count; i++) {
        if (!g_blocks[i].is_free && g_blocks[i].start == p) {
            size_t old_size = (size_t)(g_blocks[i].end - g_blocks[i].start);
            if (new_size == old_size) {
                return ptr;
            }
            /* Try to extend in place into an adjacent free block. */
            for (size_t j = 0; j < g_count; j++) {
                if (!g_blocks[j].is_free || j == i) {
                    continue;
                }
                if (g_blocks[j].start == g_blocks[i].end) {
                    size_t avail = (size_t)(g_blocks[j].end - g_blocks[j].start);
                    if (avail >= new_size - old_size) {
                        if (avail == new_size - old_size) {
                            g_blocks[i].end = g_blocks[j].end;
                            remove_block(j);
                        } else {
                            g_blocks[j].start += (uintptr_t)(new_size - old_size);
                            g_blocks[i].end += (uintptr_t)(new_size - old_size);
                        }
                        return ptr;
                    }
                }
            }
            /* Fall back to allocate-copy-free. */
            void *np = allocator_malloc(new_size);
            if (np == NULL) {
                return NULL; /* original block unchanged */
            }
            size_t keep = old_size < new_size ? old_size : new_size;
            memcpy(np, ptr, keep);
            allocator_free(ptr);
            return np;
        }
    }
    return NULL; /* unknown pointer */
}
