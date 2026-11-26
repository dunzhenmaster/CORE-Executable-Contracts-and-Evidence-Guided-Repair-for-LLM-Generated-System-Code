#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Bookkeeping lives in a fixed table of chunk descriptors owned by this
 * module.  The caller-provided pool is split into contiguous chunks; an
 * allocated chunk reserves its payload at an arbitrary offset inside the
 * chunk so that alignment can be satisfied without splitting the pool.
 */

#define ALLOC_MAX_CHUNKS 16384u
#define ALLOC_MIN_CHUNK 32u
#define ALLOC_MALLOC_ALIGN 16u

typedef struct {
    size_t off;          /* chunk region start, relative to pool base */
    size_t cap;          /* chunk region length */
    size_t payload_off;  /* payload start, relative to chunk region */
    size_t payload_len;  /* payload length handed to the caller */
    unsigned char in_use;
    unsigned char used;
} alloc_chunk_t;

static alloc_chunk_t g_chunks[ALLOC_MAX_CHUNKS];
static unsigned char *g_pool;
static size_t g_pool_size;

static int is_power_of_two(size_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

/* Smallest offset x (relative to the pool base) with (pool + x) % alignment == 0. */
static size_t base_offset_for(size_t alignment)
{
    uintptr_t base = (uintptr_t)(void *)g_pool;
    return (size_t)((alignment - (base % alignment)) % alignment);
}

/* Offset inside the chunk at which an aligned payload can start. */
static size_t payload_offset_for(size_t chunk_off, size_t alignment)
{
    size_t balign = base_offset_for(alignment);
    return (size_t)((balign + alignment - (chunk_off % alignment)) % alignment);
}

static int find_free_record(void)
{
    size_t i;
    for (i = 0; i < ALLOC_MAX_CHUNKS; i++) {
        if (!g_chunks[i].in_use) {
            return (int)i;
        }
    }
    return -1;
}

/* Best fit over free chunks: least wasted space for the requested payload. */
static int find_free_chunk(size_t alignment, size_t size, size_t *out_payload_off)
{
    int best = -1;
    size_t best_waste = 0;
    size_t best_po = 0;
    size_t i;

    for (i = 0; i < ALLOC_MAX_CHUNKS; i++) {
        const alloc_chunk_t *c = &g_chunks[i];
        size_t po;
        size_t waste;

        if (!c->in_use || c->used) {
            continue;
        }
        po = payload_offset_for(c->off, alignment);
        if (po > c->cap || size > c->cap - po) {
            continue;
        }
        waste = c->cap - (po + size);
        if (best < 0 || waste < best_waste) {
            best = (int)i;
            best_waste = waste;
            best_po = po;
        }
    }

    if (best < 0) {
        return -1;
    }
    *out_payload_off = best_po;
    return best;
}

static void *alloc_block(size_t alignment, size_t size)
{
    size_t po;
    size_t used_end;
    size_t back;
    int idx;
    alloc_chunk_t *c;

    if (g_pool == NULL || g_pool_size == 0) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }

    idx = find_free_chunk(alignment, size, &po);
    if (idx < 0) {
        return NULL;
    }
    c = &g_chunks[idx];

    used_end = po + size;
    back = c->cap - used_end;
    if (back >= ALLOC_MIN_CHUNK) {
        int slot = find_free_record();
        if (slot >= 0) {
            alloc_chunk_t *tail = &g_chunks[slot];
            tail->off = c->off + used_end;
            tail->cap = back;
            tail->payload_off = 0;
            tail->payload_len = 0;
            tail->in_use = 1;
            tail->used = 0;
            c->cap = used_end;
        }
    }

    c->payload_off = po;
    c->payload_len = size;
    c->used = 1;

    return g_pool + c->off + po;
}

static int find_used_chunk(const void *ptr)
{
    uintptr_t p = (uintptr_t)ptr;
    size_t i;

    for (i = 0; i < ALLOC_MAX_CHUNKS; i++) {
        const alloc_chunk_t *c = &g_chunks[i];
        uintptr_t start;
        uintptr_t end;

        if (!c->in_use || !c->used) {
            continue;
        }
        start = (uintptr_t)(void *)(g_pool + c->off + c->payload_off);
        end = start + c->payload_len;
        if (p >= start && p < end) {
            return (int)i;
        }
    }
    return -1;
}

static void merge_neighbors(int idx)
{
    alloc_chunk_t *c = &g_chunks[idx];
    size_t i;
    int found = 1;

    while (found) {
        found = 0;
        for (i = 0; i < ALLOC_MAX_CHUNKS; i++) {
            alloc_chunk_t *o = &g_chunks[i];
            if (!o->in_use || o->used || (int)i == idx) {
                continue;
            }
            if (o->off + o->cap == c->off) {
                c->off = o->off;
                c->cap += o->cap;
                o->in_use = 0;
                o->off = 0;
                o->cap = 0;
                found = 1;
                break;
            }
            if (o->off == c->off + c->cap) {
                c->cap += o->cap;
                o->in_use = 0;
                o->off = 0;
                o->cap = 0;
                found = 1;
                break;
            }
        }
    }
}

void allocator_init(void *pool, size_t pool_bytes)
{
    memset(g_chunks, 0, sizeof(g_chunks));
    g_pool = (unsigned char *)pool;
    g_pool_size = pool_bytes;

    if (g_pool != NULL && g_pool_size > 0) {
        g_chunks[0].off = 0;
        g_chunks[0].cap = g_pool_size;
        g_chunks[0].payload_off = 0;
        g_chunks[0].payload_len = 0;
        g_chunks[0].in_use = 1;
        g_chunks[0].used = 0;
    }
}

void *allocator_malloc(size_t size)
{
    return alloc_block(ALLOC_MALLOC_ALIGN, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!is_power_of_two(alignment)) {
        return NULL;
    }
    if (alignment < ALLOC_MALLOC_ALIGN) {
        alignment = ALLOC_MALLOC_ALIGN;
    }
    return alloc_block(alignment, size);
}

void allocator_free(void *ptr)
{
    int idx;

    if (ptr == NULL) {
        return;
    }
    idx = find_used_chunk(ptr);
    if (idx < 0) {
        return;
    }
    g_chunks[idx].used = 0;
    g_chunks[idx].payload_off = 0;
    g_chunks[idx].payload_len = 0;
    merge_neighbors(idx);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    int idx;
    size_t old_len;
    void *fresh;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    idx = find_used_chunk(ptr);
    if (idx < 0) {
        return NULL;
    }

    old_len = g_chunks[idx].payload_len;
    if (g_chunks[idx].payload_off + new_size <= g_chunks[idx].cap) {
        g_chunks[idx].payload_len = new_size;
        return ptr;
    }

    fresh = allocator_malloc(new_size);
    if (fresh == NULL) {
        return NULL;
    }
    memcpy(fresh, ptr, old_len < new_size ? old_len : new_size);
    allocator_free(ptr);
    return fresh;
}
