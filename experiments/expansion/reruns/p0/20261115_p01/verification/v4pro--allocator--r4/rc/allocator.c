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
 * Block sizes are multiples of 16 and every block starts 16-byte
 * aligned, so malloc() results are 8-byte aligned (in fact 16-byte).
 * Aligned requests are satisfied by aligning the pointer inside a
 * slightly larger block; the leading padding belongs to the same block
 * and is released together with it.
 *
 * `user_size` always records the number of bytes the caller actually
 * asked for, and the pointer's offset inside its block is derived from
 * the pointer itself.  realloc() must therefore never assume that the
 * user area starts right after the header: for aligned allocations it
 * starts later, and any split point has to be computed from that offset
 * (and rounded to the block stride) or it would cut into live data.
 *
 * Free blocks live on a doubly-linked free list sorted by ascending
 * address; adjacent free blocks are coalesced on free().  All
 * bookkeeping lives inside the pool or in the static variables below;
 * the system allocator is never called.
 */

typedef struct Block {
    size_t size;              /* total block size in bytes, header included */
    size_t user_size;         /* bytes requested by the user (in-use blocks) */
    struct Block *next;       /* free-list link, meaningful only when free */
    struct Block *prev;       /* free-list link, meaningful only when free */
    int in_use;               /* 1 while the block is handed out */
    unsigned char pad[12];    /* keeps sizeof(Block) a multiple of 16; its
                                 last 8 bytes are the back-pointer slot */
} Block;

#define HDR_SIZE ((size_t)sizeof(Block))
#define BLOCK_ALIGN ((size_t)16)
#define ROUND_MASK (BLOCK_ALIGN - (size_t)1)
#define MIN_PAYLOAD ((size_t)16)
#define MIN_SPLIT (HDR_SIZE + MIN_PAYLOAD)

_Static_assert(sizeof(Block) % BLOCK_ALIGN == 0,
               "header must keep a 16-byte stride");
_Static_assert(HDR_SIZE >= sizeof(void *),
               "header must have room for the back-pointer");

static unsigned char *g_pool;
static size_t g_pool_size;
static Block *g_free;         /* free list, sorted by ascending address */
static int g_ready;

/* The back-pointer lives in the word just before the user pointer.  It is
 * copied with memcpy so the access is safe regardless of the pointee's
 * effective type or (for interior-aligned pointers) its alignment. */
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

/* round up to a multiple of BLOCK_ALIGN */
static size_t round16(size_t n)
{
    return (n + ROUND_MASK) & ~ROUND_MASK;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = NULL;
    g_pool_size = 0;
    g_free = NULL;
    g_ready = 0;

    if (!pool || pool_bytes < MIN_SPLIT)
        return;

    uintptr_t raw = (uintptr_t)pool;
    if (raw > UINTPTR_MAX - ROUND_MASK)
        return;
    uintptr_t base = (raw + ROUND_MASK) & ~(uintptr_t)ROUND_MASK;
    size_t delta = (size_t)(base - raw);
    if (delta > pool_bytes)
        return;
    size_t avail = pool_bytes - delta;
    if (avail < MIN_SPLIT)
        return;
    avail &= ~ROUND_MASK;   /* never use a partial trailing block */

    g_pool = (unsigned char *)base;
    g_pool_size = avail;

    Block *b = (Block *)g_pool;
    b->size = avail;
    b->user_size = 0;
    b->next = NULL;
    b->prev = NULL;
    b->in_use = 0;
    g_free = b;
    g_ready = 1;
}

/* put block b back on the free list, coalescing with adjacent free blocks */
static void free_insert(Block *b)
{
    Block *p = NULL;
    Block *q = g_free;

    /* find sorted position: p < b <= q (address order) */
    while (q && (uintptr_t)q < (uintptr_t)b) {
        p = q;
        q = q->next;
    }

    b->in_use = 0;
    b->user_size = 0;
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

/* carve a block with at least `payload` bytes available after the header */
static Block *alloc_block(size_t payload)
{
    if (!g_ready)
        return NULL;
    if (payload > SIZE_MAX - HDR_SIZE - ROUND_MASK)
        return NULL;   /* round16() below would wrap */

    size_t need = round16(HDR_SIZE + payload);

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
            b->user_size = 0;
            b->next = NULL;
            b->prev = NULL;
            return b;
        }
        b = b->next;
    }
    return NULL;
}

/* Validate that u points at a live allocation and return its block.
 * Reads no memory outside the pool and rejects anything inconsistent. */
static Block *live_block(unsigned char *u)
{
    if (!g_ready)
        return NULL;

    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t end = base + g_pool_size;
    uintptr_t uaddr = (uintptr_t)u;

    if (uaddr < base || uaddr >= end || uaddr - base < HDR_SIZE)
        return NULL;

    Block *b = read_back(u);
    uintptr_t baddr = (uintptr_t)b;
    if (baddr < base || baddr >= end || end - baddr < HDR_SIZE)
        return NULL;

    size_t bsize = b->size;
    if (bsize < MIN_SPLIT || bsize > g_pool_size)
        return NULL;
    if (end - baddr < bsize)
        return NULL;
    if (uaddr < baddr + HDR_SIZE || uaddr >= baddr + bsize)
        return NULL;
    if (!b->in_use)
        return NULL;

    return b;
}

void *allocator_malloc(size_t size)
{
    if (size == 0)
        return NULL;

    Block *b = alloc_block(size);
    if (!b)
        return NULL;

    b->user_size = size;
    unsigned char *u = (unsigned char *)b + HDR_SIZE;
    write_back(u, b);
    return u;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    /* An invalid alignment (not a power of two, or not a multiple of
     * sizeof(void *)) is rejected instead of being silently rounded. */
    if (!g_ready || size == 0 || alignment == 0)
        return NULL;
    if ((alignment & (alignment - (size_t)1)) != 0)
        return NULL;   /* not a power of two */
    if (alignment % sizeof(void *) != 0)
        return NULL;   /* not a multiple of pointer size */
    if (alignment > SIZE_MAX - (size_t)1)
        return NULL;
    /* Block starts and the header end are both BLOCK_ALIGN aligned, so the
     * pointer moves up by at most alignment - BLOCK_ALIGN bytes (and not at
     * all when the alignment does not exceed the block stride). */
    size_t pad_max = alignment > BLOCK_ALIGN ? alignment - BLOCK_ALIGN : 0;
    if (size > SIZE_MAX - pad_max)
        return NULL;

    /* The user pointer never starts before the header end; from there it
     * may have to move up by at most pad_max bytes.  When it lands exactly
     * on the header end, its back-pointer slot is the last word of the
     * header, so no extra room beyond that is required. */
    size_t extra = size + pad_max;
    if (extra > SIZE_MAX - HDR_SIZE - ROUND_MASK)
        return NULL;

    Block *b = alloc_block(extra);
    if (!b)
        return NULL;

    unsigned char *start = (unsigned char *)b + HDR_SIZE;
    uintptr_t mask = (uintptr_t)alignment - (uintptr_t)1;
    uintptr_t saddr = (uintptr_t)start;
    if (saddr > UINTPTR_MAX - mask) {
        free_insert(b);
        return NULL;
    }
    uintptr_t aaddr = (saddr + mask) & ~mask;

    /* The sizing above makes this unreachable; recheck without overflow. */
    uintptr_t bend = (uintptr_t)b + b->size;
    if (aaddr > bend || size > (size_t)(bend - aaddr)) {
        free_insert(b);
        return NULL;
    }

    /* Give back the part of the block that ended up past the user range. */
    size_t offset = (size_t)(aaddr - (uintptr_t)b);
    size_t keep = round16(offset + size);
    if (keep <= b->size) {
        size_t rem = b->size - keep;
        if (rem >= MIN_SPLIT) {
            Block *nb = (Block *)((unsigned char *)b + keep);
            nb->size = rem;
            nb->user_size = 0;
            b->size = keep;
            free_insert(nb);
        }
    }

    unsigned char *u = (unsigned char *)aaddr;
    b->user_size = size;
    write_back(u, b);
    return u;
}

void allocator_free(void *ptr)
{
    if (!g_ready || !ptr)
        return;

    Block *b = live_block((unsigned char *)ptr);
    if (!b)
        return;   /* not a live pointer handed out by this allocator */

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
    Block *b = live_block(u);
    if (!b)
        return NULL;

    size_t offset = (size_t)((uintptr_t)u - (uintptr_t)b);
    size_t old_user = b->user_size;
    if (old_user > b->size - offset)
        old_user = b->size - offset;   /* defensive cap */

    if (new_size <= old_user) {
        /* shrink in place: split the tail off and keep the same pointer.
         * The split point is derived from the pointer offset, never from
         * HDR_SIZE + new_size, because u may be interior-aligned. */
        if (new_size <= SIZE_MAX - offset) {
            size_t total = offset + new_size;
            if (total <= SIZE_MAX - ROUND_MASK) {
                size_t keep = round16(total);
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
            }
        }
        return u;
    }

    /* The block may already have enough usable room: a split threshold or an
     * aligned request's padding can leave slack past user_size.  Growing
     * into that slack needs no new block and no copy at all. */
    if (new_size <= b->size - offset) {
        b->user_size = new_size;
        return u;
    }

    /* Grow in place by absorbing the physically next block when it is free
     * and large enough.  Nothing is modified unless the request is known to
     * be satisfiable, so failure leaves the original block untouched. */
    if (new_size <= SIZE_MAX - offset &&
        offset + new_size <= SIZE_MAX - ROUND_MASK) {
        size_t need = round16(offset + new_size);
        uintptr_t baddr = (uintptr_t)b;
        uintptr_t end = (uintptr_t)g_pool + g_pool_size;
        uintptr_t naddr = baddr + b->size;

        if (naddr < end && end - naddr >= HDR_SIZE) {
            Block *nb = (Block *)naddr;
            size_t nsize = nb->size;
            if (!nb->in_use && nsize >= MIN_SPLIT && nsize <= g_pool_size &&
                end - naddr >= nsize) {
                size_t combined = b->size + nsize;
                if (combined >= b->size && combined >= need) {
                    /* unlink the absorbed block from the free list */
                    if (nb->prev)
                        nb->prev->next = nb->next;
                    else
                        g_free = nb->next;
                    if (nb->next)
                        nb->next->prev = nb->prev;

                    b->size = combined;
                    size_t rem = combined - need;
                    if (rem >= MIN_SPLIT) {
                        Block *tail = (Block *)((unsigned char *)b + need);
                        tail->size = rem;
                        tail->user_size = 0;
                        free_insert(tail);
                        b->size = need;
                    }
                    b->user_size = new_size;
                    return u;
                }
            }
        }
    }

    /* fallback: allocate a new block and copy the original contents */
    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    memcpy(np, u, old_user);
    allocator_free(ptr);
    return np;
}
