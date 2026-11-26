#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * A small first-fit allocator over a caller-provided pool.
 *
 * Layout: every block of the pool starts with a header of
 * `sizeof(Block)` bytes (48 on typical 64-bit ABIs, a multiple of 16).
 * The last `sizeof(void *)` bytes of the header hold a pointer back to the
 * header itself, so any user pointer p returned by this allocator can be
 * validated and mapped back to its block by reading the word at
 * `p - sizeof(void *)`.  Rejecting a pointer whose back-pointer is not
 * exactly `p - sizeof(Block)` keeps stray/double frees harmless.
 *
 * A user pointer is always `block + sizeof(Block)`, and every block starts
 * at a 16-byte aligned address, so plain malloc results are 16-byte
 * aligned.  aligned_alloc satisfies larger alignments by placing the whole
 * block at an address whose user pointer has the requested alignment: the
 * alignment gap is split off as an ordinary free prefix block.  Because no
 * allocation ever uses an interior pointer, free()/realloc() work
 * uniformly, and realloc never splits through live user bytes.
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
    unsigned int align_log2;  /* log2 of the alignment promised to the caller */
    unsigned char back[8];    /* last word(s) of the header: back-pointer */
} Block;

#define HDR_SIZE sizeof(Block)
#define MIN_BLOCK (HDR_SIZE + 16u)   /* smallest block a split may create */
#define MALLOC_ALIGN_LOG2 4u         /* malloc promises 16-byte alignment */

_Static_assert(sizeof(Block) % 16 == 0, "header must keep a 16-byte stride");
_Static_assert(sizeof(Block) - sizeof(void *) >= offsetof(Block, back),
               "back-pointer must lie in the trailing header slot");
_Static_assert(sizeof(void *) <= sizeof(((Block *)0)->back),
               "back-pointer must fit the trailing header slot");

static unsigned char *g_pool;
static size_t g_pool_size;
static Block *g_free;         /* free list, sorted by ascending address */
static int g_ready;

static Block *read_back(const unsigned char *u)
{
    Block *b;
    memcpy(&b, u - sizeof(void *), sizeof b);
    return b;
}

static void write_back(unsigned char *u, Block *b)
{
    memcpy(u - sizeof(void *), &b, sizeof b);
}

/* round up to a multiple of 16; callers pre-check for overflow */
static size_t round16(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

static int is_power_of_two(size_t n)
{
    return n != 0 && (n & (n - 1u)) == 0;
}

static unsigned int log2_of(size_t n)
{
    unsigned int k = 0;
    while (((size_t)1u << k) < n)
        k++;
    return k;
}

static void unlink_free(Block *b)
{
    if (b->prev)
        b->prev->next = b->next;
    else
        g_free = b->next;
    if (b->next)
        b->next->prev = b->prev;
    b->next = NULL;
    b->prev = NULL;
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
    b->user_size = 0;
    b->align_log2 = 0;
    b->prev = p;
    b->next = q;
    if (p)
        p->next = b;
    else
        g_free = b;
    if (q)
        q->prev = b;

    /* merge with the physically preceding free block if adjacent */
    if (p && (unsigned char *)p + p->size == (unsigned char *)b) {
        p->size += b->size;
        p->next = q;
        if (q)
            q->prev = p;
        b = p;
    }

    /* merge with the physically following free block if adjacent */
    if (q && (unsigned char *)b + b->size == (unsigned char *)q) {
        b->size += q->size;
        b->next = q->next;
        if (q->next)
            q->next->prev = b;
    }
}

/*
 * Map a user pointer back to its in-use block, rejecting anything that is
 * not exactly a live user pointer inside the pool.
 */
static Block *block_from_user(const unsigned char *u)
{
    if (!g_ready || !u)
        return NULL;

    uintptr_t uu = (uintptr_t)u;
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t end = base + g_pool_size;

    if (uu < base + HDR_SIZE || uu >= end)
        return NULL;

    Block *b = read_back(u);
    uintptr_t bb = (uintptr_t)b;
    if (bb < base || bb > end - HDR_SIZE)
        return NULL;
    if (bb + HDR_SIZE != uu)
        return NULL;
    if (b->size < HDR_SIZE || b->size > end - bb)
        return NULL;
    if (b->user_size > b->size - HDR_SIZE)
        return NULL;
    if (!b->in_use)
        return NULL;
    return b;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = NULL;
    g_pool_size = 0;
    g_free = NULL;
    g_ready = 0;

    if (!pool || pool_bytes < MIN_BLOCK + 16u)
        return;

    uintptr_t base = ((uintptr_t)pool + 15u) & ~(uintptr_t)15u;
    size_t delta = (size_t)(base - (uintptr_t)pool);
    size_t avail = pool_bytes - delta;
    if (avail < MIN_BLOCK)
        return;

    g_pool = (unsigned char *)base;
    g_pool_size = avail & ~(size_t)15u;

    Block *b = (Block *)g_pool;
    b->size = g_pool_size;
    b->user_size = 0;
    b->next = NULL;
    b->prev = NULL;
    b->in_use = 0;
    b->align_log2 = 0;
    g_free = b;
    g_ready = 1;
}

/* carve a block of at least user_size bytes out of the free list */
static Block *alloc_block(size_t user_size)
{
    if (!g_ready || user_size == 0)
        return NULL;
    if (user_size > SIZE_MAX - HDR_SIZE - 15u)
        return NULL;

    size_t need = round16(HDR_SIZE + user_size);

    for (Block *b = g_free; b; b = b->next) {
        if (b->size < need)
            continue;

        unlink_free(b);

        /* split off the tail if it is large enough to be usable */
        size_t rem = b->size - need;
        if (rem >= MIN_BLOCK) {
            Block *nb = (Block *)((unsigned char *)b + need);
            nb->size = rem;
            nb->user_size = 0;
            nb->align_log2 = 0;
            b->size = need;
            free_insert(nb);
        }

        b->in_use = 1;
        b->user_size = user_size;
        b->align_log2 = MALLOC_ALIGN_LOG2;
        b->next = NULL;
        b->prev = NULL;
        return b;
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
    if (!g_ready)
        return NULL;
    /* size == 0 never yields an allocation */
    if (size == 0)
        return NULL;
    /* alignment must be a power of two and at least a machine word */
    if (alignment < sizeof(void *) || !is_power_of_two(alignment))
        return NULL;
    if (size > SIZE_MAX - HDR_SIZE - 15u)
        return NULL;

    size_t need = round16(HDR_SIZE + size);
    size_t eff = alignment < 16u ? 16u : alignment;

    for (Block *b = g_free; b; b = b->next) {
        size_t bsize = b->size;
        if (bsize < need)
            continue;

        uintptr_t base = (uintptr_t)b;
        /* first candidate user pointer; keep the arithmetic overflow-free */
        if ((uintptr_t)eff - 1u > UINTPTR_MAX - base - HDR_SIZE)
            continue;
        uintptr_t u = (base + HDR_SIZE + (uintptr_t)eff - 1u) &
                      ~((uintptr_t)eff - 1u);
        size_t prefix = (size_t)(u - HDR_SIZE - base);

        /* A prefix smaller than a whole block cannot be tracked on its own;
         * advance to the next aligned user pointer so the bytes before the
         * block form either no prefix at all or a reusable free block.
         * eff is a multiple of 16, so this loop runs at most 3 times. */
        while (prefix != 0 && prefix < MIN_BLOCK) {
            if ((uintptr_t)eff > UINTPTR_MAX - u)
                break;
            u += (uintptr_t)eff;
            prefix += eff;
        }

        if (prefix > bsize || bsize - prefix < need)
            continue;

        unlink_free(b);

        size_t rem = bsize - prefix - need;
        if (rem != 0 && rem < MIN_BLOCK) {
            need += rem;   /* absorb an unusably small tail */
            rem = 0;
        }

        Block *blk;
        if (prefix >= MIN_BLOCK) {
            /* keep the alignment gap as a normal free prefix block */
            b->size = prefix;
            b->user_size = 0;
            b->align_log2 = 0;
            free_insert(b);
            blk = (Block *)((unsigned char *)b + prefix);
        } else {
            /* prefix == 0: the user pointer of b is already aligned */
            blk = b;
        }

        blk->size = need;
        blk->user_size = size;
        blk->in_use = 1;
        blk->align_log2 = log2_of(eff);
        blk->next = NULL;
        blk->prev = NULL;

        if (rem >= MIN_BLOCK) {
            Block *tail = (Block *)((unsigned char *)blk + need);
            tail->size = rem;
            tail->user_size = 0;
            tail->align_log2 = 0;
            free_insert(tail);
        }

        unsigned char *up = (unsigned char *)blk + HDR_SIZE;
        write_back(up, blk);
        return up;
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    Block *b = block_from_user((const unsigned char *)ptr);
    if (!b)
        return;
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
    if (new_size > SIZE_MAX - HDR_SIZE - 15u)
        return NULL;

    unsigned char *u = (unsigned char *)ptr;
    Block *b = block_from_user(u);
    if (!b)
        return NULL;

    size_t old_user = b->user_size;

    /* shrinking: split the tail off and keep the same pointer */
    if (new_size <= old_user) {
        size_t keep = round16(HDR_SIZE + new_size);
        if (keep <= b->size) {
            size_t rem = b->size - keep;
            if (rem >= MIN_BLOCK) {
                Block *nb = (Block *)((unsigned char *)b + keep);
                nb->size = rem;
                nb->user_size = 0;
                nb->align_log2 = 0;
                b->size = keep;
                free_insert(nb);
            }
        }
        b->user_size = new_size;
        return u;
    }

    size_t need = round16(HDR_SIZE + new_size);

    /* try to grow in place by absorbing the physically next free block */
    if (b->size < need) {
        unsigned char *np = (unsigned char *)b + b->size;
        uintptr_t end = (uintptr_t)g_pool + g_pool_size;
        if ((uintptr_t)np <= end - HDR_SIZE) {
            Block *next = (Block *)np;
            size_t next_avail = (size_t)(end - (uintptr_t)np);
            if (!next->in_use && next->size >= HDR_SIZE &&
                next->size <= next_avail) {
                unlink_free(next);
                b->size += next->size;
            }
        }
    }

    if (b->size >= need) {
        size_t rem = b->size - need;
        if (rem >= MIN_BLOCK) {
            Block *nb = (Block *)((unsigned char *)b + need);
            nb->size = rem;
            nb->user_size = 0;
            nb->align_log2 = 0;
            b->size = need;
            free_insert(nb);
        }
        b->user_size = new_size;
        return u;
    }

    /* fallback: allocate a new block and copy the old contents.  Keep a
     * large alignment on a best-effort basis, then fall back to the plain
     * 16-byte alignment so a valid growth is not lost. */
    void *np = NULL;
    unsigned int lg = b->align_log2;
    if (lg > MALLOC_ALIGN_LOG2 && lg < sizeof(size_t) * 8u)
        np = allocator_aligned_alloc((size_t)1u << lg, new_size);
    if (!np)
        np = allocator_malloc(new_size);
    if (!np)
        return NULL;

    memcpy(np, u, old_user);
    allocator_free(ptr);
    return np;
}
