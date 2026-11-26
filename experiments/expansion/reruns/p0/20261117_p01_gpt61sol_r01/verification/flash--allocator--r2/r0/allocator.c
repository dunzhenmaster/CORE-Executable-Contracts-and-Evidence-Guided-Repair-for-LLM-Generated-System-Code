/*
 * allocator.c -- simple boundary-tag allocator over a caller-provided pool.
 *
 * Layout of each physical block (blocks are contiguous, 16-byte aligned):
 *
 *   [ Block header (64 bytes) ][ pad ][ payload ... ]
 *
 * The header always starts at the block start.  The payload begins at
 * block_start + hdr_off, where hdr_off = 64 + pad and pad is chosen so the
 * payload satisfies the requested alignment.  The value of hdr_off is also
 * stored in the size_t word immediately preceding the payload, which lets
 * allocator_free()/allocator_realloc() recover the header from a payload
 * pointer without any external table.
 *
 * All bookkeeping lives inside the pool or in file-scope statics; no system
 * allocator, threads, signals, atomics or filesystem access is used.
 */

#include "allocator.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define HDR_SIZE       ((size_t)64)
#define MIN_PAYLOAD    ((size_t)16)
#define MIN_BLOCK      (HDR_SIZE + MIN_PAYLOAD)
#define BASE_ALIGN     ((size_t)16)
#define BLOCK_MAGIC    ((uint32_t)0xA110CA7Eu)
#define FLAG_FREE      ((uint32_t)1u)

typedef struct Block {
    size_t        total;      /* total size of this physical block */
    size_t        prev_total; /* total size of previous physical block (0 = first) */
    size_t        req;        /* requested payload size of the current owner */
    size_t        hdr_off;    /* offset from block start to payload */
    uint32_t      flags;
    uint32_t      magic;
    struct Block *next;       /* free-list links */
    struct Block *prev;
} Block;

_Static_assert(sizeof(Block) <= HDR_SIZE, "block header too large");

static unsigned char *g_start; /* first aligned block address */
static unsigned char *g_end;   /* one past last usable byte */
static Block         *g_free;  /* head of free list */

static size_t align_up_size(size_t v, size_t a)
{
    return (v + (a - 1)) & ~(a - 1);
}

static Block *block_at(unsigned char *p)
{
    return (Block *)(void *)p;
}

static void free_list_push(Block *b)
{
    b->prev = NULL;
    b->next = g_free;
    if (g_free)
        g_free->prev = b;
    g_free = b;
}

static void free_list_remove(Block *b)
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

/* Offset from the block start at which the payload must begin so that it is
 * aligned to `align` (a power of two, >= BASE_ALIGN). */
static size_t payload_offset(const Block *b, size_t align)
{
    uintptr_t base = (uintptr_t)(const unsigned char *)b + HDR_SIZE;
    size_t pad = (size_t)((align - (base % align)) % align);
    return HDR_SIZE + pad;
}

static void block_init(Block *b, size_t total, size_t prev_total)
{
    b->total = total;
    b->prev_total = prev_total;
    b->req = 0;
    b->hdr_off = HDR_SIZE;
    b->flags = FLAG_FREE;
    b->magic = BLOCK_MAGIC;
    b->next = NULL;
    b->prev = NULL;
}

/* Carve a used block out of free block `b`.  `off` is the payload offset and
 * `size` the requested payload size.  Any usable tail becomes a free block. */
static void *carve(Block *b, size_t off, size_t size)
{
    size_t need = align_up_size(off + size, BASE_ALIGN);
    size_t old_total = b->total;
    unsigned char *next_addr = (unsigned char *)b + old_total;

    free_list_remove(b);

    if (old_total - need >= MIN_BLOCK) {
        Block *rest = block_at((unsigned char *)b + need);
        block_init(rest, old_total - need, need);
        free_list_push(rest);
        b->total = need;
        if (next_addr < g_end)
            block_at(next_addr)->prev_total = rest->total;
    } else {
        /* Consume the whole block; leftover space is retained as slack. */
        b->total = old_total;
    }

    b->hdr_off = off;
    b->req = size;
    b->flags = 0;
    b->prev = NULL;
    b->next = NULL;

    {
        void *p = (unsigned char *)b + off;
        ((size_t *)p)[-1] = off;
        return p;
    }
}

static Block *find_fit(size_t size, size_t align, size_t *off_out)
{
    Block *b;

    for (b = g_free; b != NULL; b = b->next) {
        size_t off = payload_offset(b, align);
        size_t need;

        if (off > b->total || size > b->total - off)
            continue;
        need = align_up_size(off + size, BASE_ALIGN);
        if (need <= b->total) {
            *off_out = off;
            return b;
        }
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw;
    uintptr_t s;
    uintptr_t e;

    g_start = NULL;
    g_end = NULL;
    g_free = NULL;

    if (pool == NULL || pool_bytes == 0)
        return;

    raw = (uintptr_t)pool;
    if (raw + pool_bytes < raw) /* address space overflow */
        return;

    s = (raw + (uintptr_t)(BASE_ALIGN - 1)) & ~(uintptr_t)(BASE_ALIGN - 1);
    e = (raw + pool_bytes) & ~(uintptr_t)(BASE_ALIGN - 1);

    if (e <= s || (size_t)(e - s) < MIN_BLOCK)
        return;

    g_start = (unsigned char *)s;
    g_end = (unsigned char *)e;

    {
        Block *b = block_at(g_start);
        block_init(b, (size_t)(e - s), 0);
        g_free = b;
    }
}

void *allocator_malloc(size_t size)
{
    size_t off = 0;
    Block *b;

    if (g_start == NULL)
        return NULL;
    if (size == 0)
        return NULL;
    if (size > (size_t)(g_end - g_start))
        return NULL;

    b = find_fit(size, BASE_ALIGN, &off);
    if (b == NULL)
        return NULL;
    return carve(b, off, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t off = 0;
    Block *b;

    if (g_start == NULL)
        return NULL;
    if (alignment < sizeof(void *) ||
        (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < BASE_ALIGN)
        alignment = BASE_ALIGN;
    if (size == 0)
        return NULL;
    if (size > (size_t)(g_end - g_start))
        return NULL;

    b = find_fit(size, alignment, &off);
    if (b == NULL)
        return NULL;
    return carve(b, off, size);
}

/* Map a payload pointer back to its header, or NULL if it is not ours. */
static Block *header_of(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    size_t off;

    if (g_start == NULL || p <= g_start || p >= g_end)
        return NULL;

    off = ((size_t *)p)[-1];
    if (off < HDR_SIZE || (size_t)(p - g_start) < off)
        return NULL;

    {
        Block *b = block_at(p - off);
        if ((unsigned char *)b < g_start ||
            (unsigned char *)b + HDR_SIZE > g_end)
            return NULL;
        if (b->magic != BLOCK_MAGIC || (b->flags & FLAG_FREE))
            return NULL;
        if (b->hdr_off != off)
            return NULL;
        return b;
    }
}

void allocator_free(void *ptr)
{
    Block *b;
    unsigned char *next_addr;

    if (ptr == NULL)
        return;

    b = header_of(ptr);
    if (b == NULL)
        return;

    b->flags = FLAG_FREE;
    b->req = 0;
    b->next = NULL;
    b->prev = NULL;

    /* Coalesce with following free blocks. */
    for (;;) {
        Block *n;

        next_addr = (unsigned char *)b + b->total;
        if (next_addr >= g_end)
            break;
        n = block_at(next_addr);
        if (n->magic != BLOCK_MAGIC || !(n->flags & FLAG_FREE))
            break;
        free_list_remove(n);
        b->total += n->total;
        n->magic = 0;
    }

    /* Coalesce with the preceding free block. */
    if (b->prev_total > 0) {
        unsigned char *p_addr = (unsigned char *)b - b->prev_total;
        if (p_addr >= g_start) {
            Block *p = block_at(p_addr);
            if (p->magic == BLOCK_MAGIC && (p->flags & FLAG_FREE) &&
                p->total == b->prev_total) {
                free_list_remove(p);
                p->total += b->total;
                b->magic = 0;
                b = p;
            }
        }
    }

    next_addr = (unsigned char *)b + b->total;
    if (next_addr < g_end)
        block_at(next_addr)->prev_total = b->total;

    b->hdr_off = HDR_SIZE;
    b->prev = NULL;
    b->next = NULL;
    free_list_push(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    Block *b;
    size_t off;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    b = header_of(ptr);
    if (b == NULL)
        return NULL;

    off = b->hdr_off;
    /* Bound the addition and rounding before computing a new block size. */
    if (new_size > (size_t)(g_end - g_start) - off)
        return NULL;

    if (new_size <= b->total - off) {
        /* Shrink (or same size): optionally split off a trailing free block. */
        size_t need = align_up_size(off + new_size, BASE_ALIGN);

        if (b->total - need >= MIN_BLOCK) {
            unsigned char *after_addr = (unsigned char *)b + b->total;
            Block *rest = block_at((unsigned char *)b + need);

            block_init(rest, b->total - need, need);
            b->total = need;
            /* Keep adjacent free space in a single physical block. */
            while (after_addr < g_end) {
                Block *n = block_at(after_addr);
                if (n->magic != BLOCK_MAGIC || !(n->flags & FLAG_FREE))
                    break;
                free_list_remove(n);
                rest->total += n->total;
                n->magic = 0;
                after_addr = (unsigned char *)rest + rest->total;
            }
            if (after_addr < g_end)
                block_at(after_addr)->prev_total = rest->total;
            free_list_push(rest);
        }
        b->req = new_size;
        return ptr;
    }

    /* Try to grow in place by absorbing a free successor. */
    {
        unsigned char *n_addr = (unsigned char *)b + b->total;
        size_t need = align_up_size(off + new_size, BASE_ALIGN);

        if (n_addr < g_end) {
            Block *n = block_at(n_addr);
            if (n->magic == BLOCK_MAGIC && (n->flags & FLAG_FREE) &&
                b->total + n->total >= need) {
                size_t merged = b->total + n->total;
                unsigned char *after_addr = (unsigned char *)b + merged;
                size_t rem;

                free_list_remove(n);
                n->magic = 0;
                b->total = merged;

                rem = merged - need;
                if (rem >= MIN_BLOCK) {
                    Block *rest = block_at((unsigned char *)b + need);
                    block_init(rest, rem, need);
                    b->total = need;
                    free_list_push(rest);
                    if (after_addr < g_end)
                        block_at(after_addr)->prev_total = rem;
                } else if (after_addr < g_end) {
                    block_at(after_addr)->prev_total = b->total;
                }

                b->req = new_size;
                return ptr;
            }
        }
    }

    /* Fall back to allocate-copy-free. */
    {
        void *np = allocator_malloc(new_size);
        size_t copy;

        if (np == NULL)
            return NULL;
        copy = (b->req < new_size) ? b->req : new_size;
        if (copy > 0)
            memcpy(np, ptr, copy);
        allocator_free(ptr);
        return np;
    }
}
