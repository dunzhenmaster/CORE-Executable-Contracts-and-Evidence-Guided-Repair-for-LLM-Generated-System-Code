#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Self-contained free-list allocator over a caller-provided pool.
 *
 * The pool is carved into blocks, each preceded by a block_t header.
 * Headers and payloads are 16-byte aligned; usable sizes are rounded up
 * to 16 bytes, so every header starts at a 16-aligned address. Blocks
 * are linked in address order; allocator_free() coalesces with free
 * physical neighbours.
 *
 * allocator_aligned_alloc() with an alignment larger than 16 over-
 * allocates a normal block, places the aligned payload inside it, and
 * records the mapping (aligned pointer -> underlying block) in a fixed
 * static table so allocator_free()/realloc() can find the real header.
 */

#define ALIGN 16u
#define MIN_PAYLOAD ALIGN

#define ALIGN_UP(x, a) (((x) + ((a) - 1u)) & ~((size_t)((a) - 1u)))

typedef struct block {
    size_t size;            /* usable payload bytes, multiple of ALIGN */
    unsigned free;          /* 1 when free, 0 when allocated */
    struct block *next;     /* next block in address order */
    struct block *prev;     /* previous block in address order */
} block_t;

/* Fixed table mapping aligned-allocation user pointers to their blocks. */
#define MAX_ALIGNED 1024
typedef struct {
    void *user;     /* pointer returned to the caller */
    void *raw;      /* underlying block's payload pointer */
    block_t *block; /* underlying block header */
} aligned_entry_t;

static unsigned char *g_pool;
static uintptr_t g_pool_end;
static block_t *g_head;
static aligned_entry_t g_aligned[MAX_ALIGNED];

static int is_power_of_two(size_t x)
{
    return x != 0 && (x & (x - 1u)) == 0;
}

static block_t *header_of(void *payload)
{
    return (block_t *)payload - 1;
}

static aligned_entry_t *find_aligned(void *ptr)
{
    for (size_t i = 0; i < MAX_ALIGNED; i++) {
        if (g_aligned[i].user == ptr)
            return &g_aligned[i];
    }
    return NULL;
}

static aligned_entry_t *alloc_aligned_slot(void)
{
    for (size_t i = 0; i < MAX_ALIGNED; i++) {
        if (g_aligned[i].user == NULL)
            return &g_aligned[i];
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_end = (uintptr_t)pool + pool_bytes;
    g_head = NULL;
    for (size_t i = 0; i < MAX_ALIGNED; i++) {
        g_aligned[i].user = NULL;
        g_aligned[i].raw = NULL;
        g_aligned[i].block = NULL;
    }

    if (pool == NULL || pool_bytes < sizeof(block_t) + MIN_PAYLOAD)
        return;

    uintptr_t base = ALIGN_UP((uintptr_t)pool, ALIGN);
    if (base >= g_pool_end || g_pool_end - base < sizeof(block_t) + MIN_PAYLOAD)
        return;

    size_t usable = (size_t)(g_pool_end - base) - sizeof(block_t);
    usable &= ~(size_t)(ALIGN - 1u);

    g_head = (block_t *)base;
    g_head->size = usable;
    g_head->free = 1;
    g_head->next = NULL;
    g_head->prev = NULL;
}

/* Split b if the leftover can hold a header plus a minimum payload. */
static void maybe_split(block_t *b, size_t wanted)
{
    if (b->size < wanted + sizeof(block_t) + MIN_PAYLOAD)
        return;

    block_t *nb = (block_t *)((unsigned char *)b + sizeof(block_t) + wanted);
    nb->size = b->size - wanted - sizeof(block_t);
    nb->free = 1;
    nb->prev = b;
    nb->next = b->next;
    if (b->next)
        b->next->prev = nb;
    b->next = nb;
    b->size = wanted;
}

static block_t *find_free_block(size_t wanted)
{
    for (block_t *b = g_head; b != NULL; b = b->next) {
        if (b->free && b->size >= wanted) {
            maybe_split(b, wanted);
            b->free = 0;
            return b;
        }
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    if (g_head == NULL)
        return NULL;
    if (size > SIZE_MAX - ALIGN - sizeof(block_t))
        return NULL;

    size_t wanted = size == 0 ? MIN_PAYLOAD : ALIGN_UP(size, ALIGN);
    if (wanted > g_pool_end)
        return NULL;

    block_t *b = find_free_block(wanted);
    if (b == NULL)
        return NULL;
    return (void *)(b + 1);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (g_head == NULL || !is_power_of_two(alignment))
        return NULL;
    if (size > SIZE_MAX - alignment - sizeof(void *) - sizeof(block_t))
        return NULL;

    /* Ordinary blocks are already 16-aligned, which covers small alignments. */
    if (alignment <= ALIGN)
        return allocator_malloc(size);

    size_t extra = alignment + sizeof(void *);
    size_t ask = ALIGN_UP(size + extra, ALIGN);

    void *raw = allocator_malloc(ask);
    if (raw == NULL)
        return NULL;

    block_t *under = header_of(raw);
    unsigned char *region = (unsigned char *)raw;
    uintptr_t candidate = ALIGN_UP((uintptr_t)(region + sizeof(void *)), alignment);

    if (candidate + size > (uintptr_t)region + under->size) {
        allocator_free(raw);
        return NULL;
    }

    aligned_entry_t *slot = alloc_aligned_slot();
    if (slot == NULL) {
        allocator_free(raw);
        return NULL;
    }

    ((void **)candidate)[-1] = raw;
    slot->user = (void *)candidate;
    slot->raw = raw;
    slot->block = under;
    return (void *)candidate;
}

static void coalesce(block_t *b)
{
    block_t *n = b->next;
    if (n != NULL && n->free) {
        b->size += sizeof(block_t) + n->size;
        b->next = n->next;
        if (n->next)
            n->next->prev = b;
    }

    block_t *p = b->prev;
    if (p != NULL && p->free) {
        p->size += sizeof(block_t) + b->size;
        p->next = b->next;
        if (b->next)
            b->next->prev = p;
    }
}

void allocator_free(void *ptr)
{
    if (ptr == NULL)
        return;

    /* Aligned allocation: free the underlying block instead. */
    aligned_entry_t *e = find_aligned(ptr);
    if (e != NULL) {
        void *raw = e->raw;
        e->user = NULL;
        e->raw = NULL;
        e->block = NULL;
        allocator_free(raw);
        return;
    }

    uintptr_t addr = (uintptr_t)ptr;
    if (g_pool == NULL || addr < (uintptr_t)g_pool || addr >= g_pool_end)
        return;

    block_t *b = header_of(ptr);
    if (b->free)
        return; /* double-free guard */

    b->free = 1;
    coalesce(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - ALIGN - sizeof(block_t))
        return NULL;

    aligned_entry_t *e = find_aligned(ptr);
    block_t *b = e != NULL ? e->block : header_of(ptr);
    size_t old_size = b->size;
    size_t wanted = ALIGN_UP(new_size, ALIGN);

    if (b->size >= wanted)
        return ptr;

    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;

    size_t copy_bytes = old_size < new_size ? old_size : new_size;
    memcpy(np, ptr, copy_bytes);

    if (e != NULL) {
        void *raw = e->raw;
        e->user = NULL;
        e->raw = NULL;
        e->block = NULL;
        allocator_free(raw);
    } else {
        allocator_free(ptr);
    }
    return np;
}
