#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * A small first-fit allocator over a caller-provided pool.
 *
 * Layout: every block of the pool starts with a header of
 * `sizeof(Block)` bytes (48 on typical 64-bit ABIs, a multiple of 16).
 * The last 8 bytes of the header hold a pointer back to the header
 * itself, so any user pointer p returned by this allocator can always
 * be reclaimed by reading the word at `p - sizeof(void *)`.  That also
 * lets aligned_alloc hand out an interior-aligned pointer and still
 * support free()/realloc() on it.
 *
 * Free blocks live on a singly-/doubly-linked free list sorted by
 * ascending address; adjacent free blocks are coalesced on free().
 * All bookkeeping lives inside the pool or in the static variables
 * below; the system allocator is never called.
 */

typedef struct Block {
    size_t size;              /* total block size in bytes, header included */
    size_t user_size;         /* bytes requested by the user (in-use blocks) */
    struct Block *next;       /* free-list link, meaningful only when free */
    struct Block *prev;       /* free-list link, meaningful only when free */
    int in_use;               /* 1 while the block is handed out */
    unsigned char pad[12];    /* keeps sizeof(Block) a multiple of 16 */
} Block;

#define HDR_SIZE sizeof(Block)
#define MIN_SPLIT (HDR_SIZE + 16u)

_Static_assert(sizeof(Block) % 16 == 0, "header must keep a 16-byte stride");

static unsigned char *g_pool;
static size_t g_pool_size;
static Block *g_free;         /* free list, sorted by ascending address */
static int g_ready;

static Block *read_back(const unsigned char *u)
{
    Block *b;
    memcpy(&b, u - sizeof b, sizeof b);
    return b;
}

static void write_back(unsigned char *u, Block *b)
{
    memcpy(u - sizeof b, &b, sizeof b);
}

/* Validate offsets before dereferencing metadata or forming pool pointers. */
static Block *user_block(const unsigned char *u)
{
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t addr = (uintptr_t)u;
    if (!g_ready || addr < base || addr - base < HDR_SIZE ||
        addr - base >= g_pool_size)
        return NULL;

    Block *b = read_back(u);
    uintptr_t block = (uintptr_t)b;
    if (block < base || block - base > g_pool_size - HDR_SIZE ||
        (block - base) % 16u != 0)
        return NULL;
    if (b->size < HDR_SIZE || b->size % 16u != 0 ||
        b->size > g_pool_size - (block - base) ||
        addr < block || addr - block < HDR_SIZE ||
        addr - block >= b->size || !b->in_use)
        return NULL;
    return b;
}

/* round up to a multiple of 16 */
static size_t round16(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = NULL;
    g_pool_size = 0;
    g_free = NULL;
    g_ready = 0;

    if (!pool || pool_bytes < MIN_SPLIT + 16u ||
        pool_bytes > UINTPTR_MAX - (uintptr_t)pool)
        return;

    uintptr_t base = ((uintptr_t)pool + 15u) & ~(uintptr_t)15u;
    size_t delta = (size_t)(base - (uintptr_t)pool);
    size_t avail = pool_bytes - delta;   /* delta <= 15 < pool_bytes */
    if (avail < MIN_SPLIT)
        return;

    g_pool = (unsigned char *)base;
    g_pool_size = avail & ~(size_t)15u;

    Block *b = (Block *)g_pool;
    b->size = g_pool_size;
    b->user_size = 0;
    b->next = NULL;
    b->prev = NULL;
    b->in_use = 0;
    g_free = b;
    g_ready = 1;
}

/* put block b (in-use or freshly split) back on the free list, coalescing */
static void free_insert(Block *b)
{
    Block *p = NULL;
    Block *q = g_free;

    /* find sorted position: p < b <= q */
    while (q && q < b) {
        p = q;
        q = q->next;
    }

    b->in_use = 0;
    b->prev = p;
    b->next = q;
    if (p)
        p->next = b;
    else
        g_free = b;
    if (q)
        q->prev = b;

    /* merge with the physically preceding free block if adjacent */
    if (p && (Block *)((unsigned char *)p + p->size) == b) {
        p->size += b->size;
        p->next = q;
        if (q)
            q->prev = p;
        b = p;
    }

    /* merge with the physically following free block if adjacent */
    if (q && (Block *)((unsigned char *)b + b->size) == q) {
        b->size += q->size;
        b->next = q->next;
        if (q->next)
            q->next->prev = b;
    }
}

/* carve a block of at least user_size bytes out of the free list */
static Block *alloc_block(size_t user_size)
{
    if (!g_ready)
        return NULL;
    if (user_size == 0 || user_size > SIZE_MAX - HDR_SIZE - 15u)
        return NULL;

    size_t need = round16(HDR_SIZE + user_size);

    Block *b = g_free;
    while (b) {
        if (b->size >= need) {
            /* unlink from the free list */
            if (b->prev)
                b->prev->next = b->next;
            else
                g_free = b->next;
            if (b->next)
                b->next->prev = b->prev;

            /* split off the tail if it is large enough to be usable */
            size_t rem = b->size - need;
            if (rem >= MIN_SPLIT) {
                Block *nb = (Block *)((unsigned char *)b + need);
                nb->size = rem;
                nb->user_size = 0;
                free_insert(nb);
                b->size = need;
            }

            b->in_use = 1;
            b->user_size = user_size;
            b->next = NULL;
            b->prev = NULL;
            return b;
        }
        b = b->next;
    }
    return NULL;
}

void *allocator_malloc(size_t size)
{
    Block *b = alloc_block(size);
    if (!b)
        return NULL;
    unsigned char *u = (unsigned char *)b + HDR_SIZE;
    write_back(u, b);
    return u;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!g_ready || size == 0 || alignment < sizeof(void *) ||
        (alignment & (alignment - 1u)) != 0)
        return NULL;
    if (alignment <= 16u)
        return allocator_malloc(size);
    if (size > SIZE_MAX - (alignment - 1u))
        return NULL;

    /* The header already reserves a back-pointer slot; only alignment
     * padding must be added to the requested payload. */
    Block *b = alloc_block(size + alignment - 1u);
    if (!b)
        return NULL;

    unsigned char *start = (unsigned char *)b + HDR_SIZE;
    size_t padding = (size_t)(-(uintptr_t)start & (alignment - 1u));
    unsigned char *a = start + padding;
    if (size > b->size - HDR_SIZE - padding) {
        free_insert(b);
        return NULL;
    }

    b->user_size = size;
    write_back(a, b);
    return a;
}

void allocator_free(void *ptr)
{
    if (!g_ready || !ptr)
        return;

    Block *b = user_block((const unsigned char *)ptr);
    if (b)
        free_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (!g_ready)
        return NULL;
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    unsigned char *u = (unsigned char *)ptr;
    Block *b = user_block(u);
    if (!b)
        return NULL;

    /* Aligned allocations can start inside the block's payload.  Both
     * splitting and growth must include that prefix in the block size. */
    size_t offset = (size_t)(u - (unsigned char *)b);
    if (new_size > SIZE_MAX - offset - 15u)
        return NULL;
    size_t need = round16(offset + new_size);
    size_t old_user = b->user_size;
    if (old_user > b->size - offset)
        old_user = b->size - offset;

    if (need <= b->size) {
        size_t rem = b->size - need;
        if (rem >= MIN_SPLIT) {
            Block *nb = (Block *)((unsigned char *)b + need);
            nb->size = rem;
            nb->user_size = 0;
            b->size = need;
            free_insert(nb);
        }
        b->user_size = new_size;
        return u;
    }

    /* Absorb the next free block only when it can satisfy the request;
     * a failed realloc must leave the original allocation unchanged. */
    Block *next_phys = (Block *)((unsigned char *)b + b->size);
    if ((unsigned char *)next_phys < g_pool + g_pool_size &&
        !next_phys->in_use &&
        next_phys->size >= HDR_SIZE &&
        next_phys->size <= (size_t)(g_pool + g_pool_size -
                                   (unsigned char *)next_phys) &&
        next_phys->size >= need - b->size) {
        if (next_phys->prev)
            next_phys->prev->next = next_phys->next;
        else
            g_free = next_phys->next;
        if (next_phys->next)
            next_phys->next->prev = next_phys->prev;

        b->size += next_phys->size;
        size_t rem = b->size - need;
        if (rem >= MIN_SPLIT) {
            Block *nb = (Block *)((unsigned char *)b + need);
            nb->size = rem;
            nb->user_size = 0;
            b->size = need;
            free_insert(nb);
        }
        b->user_size = new_size;
        return u;
    }

    /* fallback: allocate a new block and copy the old contents */
    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    size_t copy = old_user < new_size ? old_user : new_size;
    memcpy(np, u, copy);
    allocator_free(ptr);
    return np;
}
