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
    return *(Block *const *)(u - sizeof(void *));
}

static void write_back(unsigned char *u, Block *b)
{
    *(Block **)(u - sizeof(void *)) = b;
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

    if (!pool || pool_bytes < MIN_SPLIT + 16u)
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
    if (user_size > SIZE_MAX - HDR_SIZE)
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
    if (!g_ready || size == 0)
        return NULL;
    if (alignment == 0)
        alignment = 1;
    if (alignment < sizeof(void *))
        alignment = sizeof(void *);
    if (size > SIZE_MAX - alignment - sizeof(void *))
        return NULL;

    /* extra room guarantees an aligned interior pointer with a slot for
     * the back-pointer right before it */
    size_t extra = size + alignment + sizeof(void *);
    Block *b = alloc_block(extra);
    if (!b)
        return NULL;

    unsigned char *start = (unsigned char *)b + HDR_SIZE + sizeof(void *);
    unsigned char *end = (unsigned char *)b + b->size;
    unsigned char *a = start;
    while ((uintptr_t)a % alignment != 0u)
        a++;

    if (a + size > end) {   /* defensive; sizing above makes this unreachable */
        free_insert(b);
        return NULL;
    }

    write_back(a, b);
    return a;
}

void allocator_free(void *ptr)
{
    if (!g_ready || !ptr)
        return;

    unsigned char *u = (unsigned char *)ptr;
    if (u < g_pool + sizeof(void *) || u >= g_pool + g_pool_size)
        return;   /* not inside the managed pool */

    Block *b = read_back(u);
    if ((unsigned char *)b < g_pool || (unsigned char *)b >= g_pool + g_pool_size)
        return;
    if (b->size < HDR_SIZE)
        return;
    if ((unsigned char *)b + HDR_SIZE > u)
        return;
    if ((unsigned char *)b + b->size < u)
        return;
    if ((unsigned char *)b + b->size > g_pool + g_pool_size)
        return;
    if (!b->in_use)
        return;   /* already freed (or never handed out) */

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
    if (new_size > SIZE_MAX - HDR_SIZE)
        return NULL;

    unsigned char *u = (unsigned char *)ptr;
    if (u < g_pool + sizeof(void *) || u >= g_pool + g_pool_size)
        return NULL;

    Block *b = read_back(u);
    if ((unsigned char *)b < g_pool || (unsigned char *)b >= g_pool + g_pool_size)
        return NULL;
    if (b->size < HDR_SIZE || (unsigned char *)b + HDR_SIZE > u)
        return NULL;
    if ((unsigned char *)b + b->size < u ||
        (unsigned char *)b + b->size > g_pool + g_pool_size)
        return NULL;
    if (!b->in_use)
        return NULL;

    size_t old_user = b->user_size;
    if (old_user > b->size - HDR_SIZE)
        old_user = b->size - HDR_SIZE;   /* defensive cap */

    /* shrinking: split the tail off and keep the same pointer */
    if (old_user >= new_size) {
        size_t keep = round16(HDR_SIZE + new_size);
        if (keep <= b->size) {
            size_t rem = b->size - keep;
            if (rem >= MIN_SPLIT) {
                Block *nb = (Block *)((unsigned char *)b + keep);
                nb->size = rem;
                nb->user_size = 0;
                b->size = keep;
                free_insert(nb);
            }
            b->user_size = new_size;
        }
        return u;
    }

    /* try to grow in place by absorbing the next physical block */
    Block *next_phys = (Block *)((unsigned char *)b + b->size);
    if ((unsigned char *)next_phys < g_pool + g_pool_size &&
        !next_phys->in_use &&
        next_phys->size >= HDR_SIZE &&
        (unsigned char *)next_phys + next_phys->size <= g_pool + g_pool_size) {
        /* unlink next_phys from the free list */
        if (next_phys->prev)
            next_phys->prev->next = next_phys->next;
        else
            g_free = next_phys->next;
        if (next_phys->next)
            next_phys->next->prev = next_phys->prev;

        b->size += next_phys->size;

        size_t need = round16(HDR_SIZE + new_size);
        if (b->size >= need) {
            size_t rem = b->size - need;
            if (rem >= MIN_SPLIT) {
                Block *nb = (Block *)((unsigned char *)b + need);
                nb->size = rem;
                nb->user_size = 0;
                free_insert(nb);
                b->size = need;
            }
            b->user_size = new_size;
            return u;
        }
        /* keep the enlarged block; a later free() recovers the space */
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
