#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Bookkeeping lives entirely in fixed static arrays owned by this module.
 *
 * Free space is tracked as a list of non-overlapping ranges sorted by
 * start address; adjacent ranges are always coalesced on insert.
 *
 * Live allocations are tracked in a separate fixed table so realloc can
 * find the old size and free can return the exact range.
 */

#define ALLOC_MAX_RANGES 4096
#define ALLOC_MAX_BLOCKS 65536

static uintptr_t g_pool_start;
static size_t g_pool_size;

/* Free ranges: sorted ascending by start, never adjacent to each other. */
static uintptr_t g_free_start[ALLOC_MAX_RANGES];
static size_t g_free_size[ALLOC_MAX_RANGES];
static size_t g_free_count;

/* Live blocks. */
static uintptr_t g_live_ptr[ALLOC_MAX_BLOCKS];
static size_t g_live_size[ALLOC_MAX_BLOCKS];
static size_t g_live_count;

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned;

    g_free_count = 0;
    g_live_count = 0;
    g_pool_start = 0;
    g_pool_size = 0;

    if (pool == 0 || pool_bytes == 0)
        return;

    /* Align the usable start up to a pointer boundary. */
    aligned = (start + (uintptr_t)sizeof(void *) - 1) &
              ~((uintptr_t)sizeof(void *) - 1);
    if (aligned >= start + pool_bytes)
        return;

    g_pool_start = aligned;
    g_pool_size = (size_t)(start + pool_bytes - aligned);

    g_free_start[0] = aligned;
    g_free_size[0] = g_pool_size;
    g_free_count = 1;
}

/* Insert [start, start+size) into the free list, coalescing neighbors. */
static int free_insert(uintptr_t start, size_t size)
{
    size_t i = 0;
    size_t left_idx = SIZE_MAX; /* index of the entry ending at `start` */
    size_t right_idx = SIZE_MAX; /* index of the entry starting at end */

    if (size == 0)
        return 1;

    while (i < g_free_count && g_free_start[i] + g_free_size[i] <= start)
        i++;
    if (i > 0 && g_free_start[i - 1] + g_free_size[i - 1] == start)
        left_idx = i - 1;
    if (i < g_free_count && g_free_start[i] == start + size)
        right_idx = i;

    if (left_idx != SIZE_MAX && right_idx != SIZE_MAX) {
        /* Bridge both neighbors. */
        g_free_size[left_idx] += size + g_free_size[right_idx];
        memmove(&g_free_start[right_idx], &g_free_start[right_idx + 1],
                (g_free_count - right_idx - 1) * sizeof(g_free_start[0]));
        memmove(&g_free_size[right_idx], &g_free_size[right_idx + 1],
                (g_free_count - right_idx - 1) * sizeof(g_free_size[0]));
        g_free_count--;
    } else if (left_idx != SIZE_MAX) {
        g_free_size[left_idx] += size;
    } else if (right_idx != SIZE_MAX) {
        g_free_start[right_idx] = start;
        g_free_size[right_idx] += size;
    } else {
        if (g_free_count >= ALLOC_MAX_RANGES)
            return 0;
        memmove(&g_free_start[i + 1], &g_free_start[i],
                (g_free_count - i) * sizeof(g_free_start[0]));
        memmove(&g_free_size[i + 1], &g_free_size[i],
                (g_free_count - i) * sizeof(g_free_size[0]));
        g_free_start[i] = start;
        g_free_size[i] = size;
        g_free_count++;
    }
    return 1;
}

static void *allocate_aligned(size_t alignment, size_t size)
{
    size_t i;

    if (size == 0 || alignment == 0)
        return NULL;
    if (size > g_pool_size) /* quick reject, also guards overflow below */
        return NULL;

    for (i = 0; i < g_free_count; i++) {
        uintptr_t fs = g_free_start[i];
        size_t fsize = g_free_size[i];
        uintptr_t fend = fs + fsize;
        uintptr_t a;

        if (fend < fs) /* overflow guard */
            continue;
        a = (fs + (uintptr_t)alignment - 1) & ~((uintptr_t)alignment - 1);
        if (a < fs || a > fend || (size_t)(fend - a) < size)
            continue;

        /* Carve [a, a+size) out of range i. */
        if (a == fs) {
            if ((size_t)(fend - a) == size) {
                memmove(&g_free_start[i], &g_free_start[i + 1],
                        (g_free_count - i - 1) * sizeof(g_free_start[0]));
                memmove(&g_free_size[i], &g_free_size[i + 1],
                        (g_free_count - i - 1) * sizeof(g_free_size[0]));
                g_free_count--;
            } else {
                g_free_start[i] = a + size;
                g_free_size[i] = (size_t)(fend - a) - size;
            }
        } else {
            /* Keep left remainder, replace range with left part. */
            g_free_size[i] = (size_t)(a - fs);
            if (a + size < fend) {
                if (!free_insert(a + size, (size_t)(fend - a) - size))
                    return NULL; /* table full: leave state untouched */
            }
        }

        if (g_live_count >= ALLOC_MAX_BLOCKS) {
            /* Undo: give the space back before failing. */
            (void)free_insert(a, size);
            return NULL;
        }
        g_live_ptr[g_live_count] = a;
        g_live_size[g_live_count] = size;
        g_live_count++;
        return (void *)a;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocate_aligned(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    /* alignment must be a power of two and a multiple of sizeof(void*) */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL;
    return allocate_aligned(alignment, size);
}

void allocator_free(void *ptr)
{
    uintptr_t p = (uintptr_t)ptr;
    size_t i;

    if (ptr == NULL)
        return;

    for (i = 0; i < g_live_count; i++) {
        if (g_live_ptr[i] == p) {
            uintptr_t start = g_live_ptr[i];
            size_t size = g_live_size[i];
            /* Remove from live table (order does not matter). */
            g_live_ptr[i] = g_live_ptr[g_live_count - 1];
            g_live_size[i] = g_live_size[g_live_count - 1];
            g_live_count--;
            (void)free_insert(start, size);
            return;
        }
    }
    /* Not a live block: contract only hands us valid pointers; ignore. */
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    size_t i;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    for (i = 0; i < g_live_count; i++) {
        if (g_live_ptr[i] == (uintptr_t)ptr) {
            size_t old_size = g_live_size[i];
            void *newp = allocator_malloc(new_size);
            if (newp == NULL)
                return NULL; /* original block unchanged */
            memcpy(newp, ptr, old_size < new_size ? old_size : new_size);
            allocator_free(ptr);
            return newp;
        }
    }
    return NULL; /* not a live pointer */
}
