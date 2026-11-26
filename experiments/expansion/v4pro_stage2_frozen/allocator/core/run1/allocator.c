#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * Every block, allocated or free, carries a boundary tag: an 8-byte header at
 * the start and an 8-byte footer at the end. The header stores the total block
 * size (always a multiple of 8) with bit 0 set when the block is free; the
 * footer stores the block size, so a free operation can reach the previous
 * block. Free blocks form a singly linked list; the link lives in the first
 * 8 bytes of the payload area. The smallest free block is therefore 24 bytes.
 *
 * All bookkeeping lives inside the caller-provided pool or in the static
 * variables below; no system allocator is used.
 */

typedef unsigned char u8;

#define HDR       (sizeof(size_t))  /* 8 on 64-bit platforms */
#define MIN_FREE  (3 * HDR)         /* header + link + footer */
#define SIZE_MASK (~(size_t)7u)

static u8    *g_base;       /* first usable byte of the pool (8-aligned) */
static size_t g_bytes;      /* usable pool bytes, multiple of 8 */
static u8    *g_free_head;  /* head of the free list */

static size_t block_size(const u8 *b)
{
    return *(const size_t *)b & SIZE_MASK;
}

static int block_is_free(const u8 *b)
{
    return (int)(*(const size_t *)b & (size_t)1u);
}

static void set_header(u8 *b, size_t sz, int is_free)
{
    *(size_t *)b = sz | (size_t)(is_free ? 1 : 0);
}

static void set_footer(u8 *b, size_t sz)
{
    *(size_t *)(b + sz - HDR) = sz;
}

static void unlink_block(u8 *b)
{
    u8 *prev = NULL;
    u8 *cur = g_free_head;

    while (cur != NULL) {
        if (cur == b) {
            if (prev != NULL)
                *(u8 **)(prev + HDR) = *(u8 **)(cur + HDR);
            else
                g_free_head = *(u8 **)(cur + HDR);
            return;
        }
        prev = cur;
        cur = *(u8 **)(cur + HDR);
    }
}

static void insert_free(u8 *b, size_t sz)
{
    set_header(b, sz, 1);
    set_footer(b, sz);
    *(u8 **)(b + HDR) = g_free_head;
    g_free_head = b;
}

/* Merge the block physically following b into b, if that neighbor is free. */
static size_t merge_right(u8 *b, size_t sz)
{
    u8 *end = g_base + g_bytes;
    u8 *nxt = b + sz;

    if (nxt < end && block_is_free(nxt)) {
        unlink_block(nxt);
        sz += block_size(nxt);
    }
    set_header(b, sz, 1);
    set_footer(b, sz);
    return sz;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t a;
    uintptr_t base;
    size_t usable;

    g_base = NULL;
    g_bytes = 0;
    g_free_head = NULL;

    if (pool == NULL || pool_bytes == 0)
        return;

    a = (uintptr_t)pool;
    base = (a + 7u) & ~(uintptr_t)7u;
    if (base - a >= pool_bytes)
        return;

    usable = (pool_bytes - (size_t)(base - a)) & SIZE_MASK;
    g_base = (u8 *)base;
    g_bytes = usable;
    if (usable >= MIN_FREE)
        insert_free(g_base, usable);
}

void *allocator_malloc(size_t size)
{
    u8 *prev;
    u8 *cur;
    size_t need;

    if (g_base == NULL || size == 0)
        return NULL;
    if (size > SIZE_MAX - (HDR + HDR + 7u))
        return NULL;
    need = (size + HDR + HDR + 7u) & SIZE_MASK;

    prev = NULL;
    cur = g_free_head;
    while (cur != NULL) {
        size_t bsz = block_size(cur);

        if (bsz >= need) {
            if (prev != NULL)
                *(u8 **)(prev + HDR) = *(u8 **)(cur + HDR);
            else
                g_free_head = *(u8 **)(cur + HDR);

            /* Carve `need` bytes; hand the tail back if it is big enough. */
            if (bsz - need >= MIN_FREE) {
                insert_free(cur + need, bsz - need);
                set_header(cur, need, 0);
                set_footer(cur, need);
            } else {
                set_header(cur, bsz, 0);
                set_footer(cur, bsz);
            }
            return cur + HDR;
        }
        prev = cur;
        cur = *(u8 **)(cur + HDR);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    u8 *prev;
    u8 *cur;

    if (g_base == NULL || size == 0)
        return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (size > SIZE_MAX - (HDR + HDR + 7u))
        return NULL;

    prev = NULL;
    cur = g_free_head;
    while (cur != NULL) {
        size_t bsz = block_size(cur);
        uintptr_t addr = (uintptr_t)cur;
        uintptr_t a1 = alignment - 1u;
        uintptr_t p;          /* candidate payload address inside this block */
        uintptr_t sliver;     /* leading fragment that must become a free block */
        uintptr_t total;

        if (a1 > UINTPTR_MAX - (addr + HDR))
            goto next_block;
        p = (addr + HDR + a1) & ~a1;

        /* The leading sliver must be empty or large enough to stand alone. */
        sliver = p - addr - HDR;
        while (sliver != 0 && sliver < MIN_FREE) {
            if (p > UINTPTR_MAX - alignment)
                goto next_block;
            p += alignment;
            sliver += alignment;
        }

        total = sliver + HDR + size + HDR;
        total = (total + 7u) & ~(uintptr_t)7u;
        if (total > (uintptr_t)bsz)
            goto next_block;

        /* Carve: sliver (free) + allocation block + tail (free, if large). */
        if (prev != NULL)
            *(u8 **)(prev + HDR) = *(u8 **)(cur + HDR);
        else
            g_free_head = *(u8 **)(cur + HDR);

        if (sliver != 0)
            insert_free(cur, (size_t)sliver);

        {
            u8 *nb = cur + sliver;
            size_t rest = bsz - (size_t)sliver;
            size_t need = (size_t)total - (size_t)sliver;

            if (rest - need >= MIN_FREE) {
                insert_free(nb + need, rest - need);
                set_header(nb, need, 0);
                set_footer(nb, need);
            } else {
                set_header(nb, rest, 0);
                set_footer(nb, rest);
            }
            return nb + HDR; /* payload starts at p, which is aligned */
        }

    next_block:
        prev = cur;
        cur = *(u8 **)(cur + HDR);
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    u8 *b;
    u8 *end;
    size_t sz;

    if (ptr == NULL || g_base == NULL)
        return;

    b = (u8 *)ptr - HDR;
    end = g_base + g_bytes;
    if (b < g_base || b >= end || (uintptr_t)ptr % HDR != 0u || block_is_free(b))
        return;

    sz = block_size(b);
    if (b + sz > end)
        return;

    /* Coalesce with the previous block when it is free. */
    if (b > g_base) {
        u8 *pb = b - block_size(b - HDR);

        if (pb >= g_base && block_is_free(pb)) {
            unlink_block(pb);
            b = pb;
            sz += block_size(pb);
        }
    }

    sz = merge_right(b, sz);
    insert_free(b, sz);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    u8 *b;
    u8 *end;
    size_t bsz;
    size_t old_size;
    size_t need;

    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (g_base == NULL)
        return NULL;
    if (new_size > SIZE_MAX - (HDR + HDR + 7u))
        return NULL;
    need = (new_size + HDR + HDR + 7u) & SIZE_MASK;

    b = (u8 *)ptr - HDR;
    end = g_base + g_bytes;
    if (b < g_base || b >= end || (uintptr_t)ptr % HDR != 0u || block_is_free(b))
        return NULL; /* not a valid live block: leave everything unchanged */

    bsz = block_size(b);
    if (b + bsz > end)
        return NULL;
    old_size = bsz - HDR - HDR;

    if (need <= bsz) {
        /* Shrinks (or fits) in place; give the tail back if it is big enough. */
        if (bsz - need >= MIN_FREE) {
            u8 *tail = b + need;
            size_t tsz = merge_right(tail, bsz - need);

            insert_free(tail, tsz);
            set_header(b, need, 0);
            set_footer(b, need);
        }
        return ptr;
    }

    /* Try to grow into a free right neighbor. */
    {
        u8 *nxt = b + bsz;

        if (nxt < end && block_is_free(nxt)) {
            size_t combined = bsz + block_size(nxt);

            if (combined >= need) {
                unlink_block(nxt);
                set_header(b, combined, 0);
                set_footer(b, combined);
                if (combined - need >= MIN_FREE) {
                    insert_free(b + need, combined - need);
                    set_header(b, need, 0);
                    set_footer(b, need);
                }
                return ptr;
            }
        }
    }

    /* Allocate a fresh block, copy, then release the old one. */
    {
        void *np = allocator_malloc(new_size);

        if (np == NULL)
            return NULL; /* old block is left untouched */
        memcpy(np, ptr, old_size < new_size ? old_size : new_size);
        allocator_free(ptr);
        return np;
    }
}
