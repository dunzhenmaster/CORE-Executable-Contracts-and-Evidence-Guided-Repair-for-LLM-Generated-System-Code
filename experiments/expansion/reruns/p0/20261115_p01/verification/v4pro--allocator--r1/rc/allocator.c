/*
 * allocator.c — fixed-pool allocator with an in-pool free list.
 *
 * All bookkeeping lives inside the caller-provided pool (block headers) or
 * in this module's own static variables; the system allocator is never
 * called, and no threads, signals, atomics or file I/O are used.
 *
 * Layout: every block is preceded by a 16-byte header (usable size, with
 * the low bit of `size` set while the block is in use, plus a free-list
 * link). The first header is placed so that the user region (header + 16)
 * is 16-byte aligned, and requested sizes are rounded up to multiples of
 * 16, so every split or coalesce keeps that invariant. Aligned allocations
 * with larger power-of-two alignments carve a block at the aligned
 * position and leave the leading fragment (0 or more bytes) on the free
 * list.
 */
#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct block block;
struct block {
    size_t size; /* usable bytes; low bit = 1 while the block is in use */
    block *next; /* free-list link (valid only while the block is free) */
};

_Static_assert(sizeof(block) == 16, "header layout assumes 16-byte blocks");

#define HDR sizeof(block)   /* header size = 16 */
#define MIN_ALIGN 16u

static unsigned char *g_pool;
static unsigned char *g_pool_end;
static size_t g_pool_bytes;
static block *g_free_head;
static int g_ready;

static size_t round_up(size_t v, size_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static uintptr_t align_addr(uintptr_t v, uintptr_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static void *user_of(block *b)
{
    return (unsigned char *)b + HDR;
}

static block *block_of(void *p)
{
    return (block *)((unsigned char *)p - HDR);
}

static void list_insert(block *b)
{
    b->next = g_free_head;
    g_free_head = b;
}

static void list_remove(block *b)
{
    if (g_free_head == b) {
        g_free_head = b->next;
        return;
    }
    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if (cur->next == b) {
            cur->next = b->next;
            return;
        }
    }
}

static block *list_find_at(unsigned char *addr)
{
    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if ((unsigned char *)cur == addr)
            return cur;
    }
    return NULL;
}

static block *list_find_ending_at(unsigned char *addr)
{
    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if ((unsigned char *)cur + HDR + cur->size == addr)
            return cur;
    }
    return NULL;
}

/* Put `b` (not currently on the free list, size stored without the in-use
 * bit) on the free list, merging it with free neighbours so that no two
 * adjacent free blocks are ever kept. */
static void release_block(block *b)
{
    b->size &= ~(size_t)1;

    /* Absorb free blocks immediately after `b`. */
    for (;;) {
        unsigned char *end = (unsigned char *)b + HDR + b->size;
        if (end >= g_pool_end)
            break;
        block *nxt = list_find_at(end);
        if (nxt == NULL)
            break;
        list_remove(nxt);
        b->size += HDR + nxt->size;
    }

    /* Absorb the free block immediately before `b`, if there is one. */
    for (;;) {
        block *prev = list_find_ending_at((unsigned char *)b);
        if (prev == NULL)
            break;
        list_remove(prev);
        prev->size += HDR + b->size;
        b = prev;
    }

    b->next = NULL;
    list_insert(b);
}

/* Carve `n` (a multiple of 16) bytes out of free block `b` (on the free
 * list) and return the user pointer. The remainder, if it can hold a
 * header plus at least one alignment unit, stays on the free list. */
static void *carve(block *b, size_t n)
{
    list_remove(b);
    if (b->size >= n + 2 * HDR) {
        block *rest = (block *)((unsigned char *)b + HDR + n);
        rest->size = b->size - HDR - n;
        rest->next = NULL;
        list_insert(rest);
        b->size = n;
    }
    b->size |= 1;
    return user_of(b);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_end = g_pool;
    g_pool_bytes = pool_bytes;
    g_free_head = NULL;
    g_ready = 0;
    if (g_pool == NULL || g_pool_bytes < HDR)
        return;
    if (pool_bytes > (size_t)(UINTPTR_MAX - (uintptr_t)g_pool))
        return;
    g_pool_end = g_pool + g_pool_bytes;

    /* Place the first header so its user region is 16-byte aligned. */
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t first = align_addr(base + HDR, MIN_ALIGN) - HDR;
    size_t pad = (size_t)(first - base);
    size_t usable = g_pool_bytes - pad;
    /* Every block keeps the 16-byte grid: a size that is not a whole
     * number of alignment units would push the following headers (and
     * therefore user pointers) off that grid, so the ragged tail of the
     * pool is left unused. Rounding the request sizes makes this capacity
     * neutral: the same requests fit either way. */
    usable &= ~(size_t)(MIN_ALIGN - 1);
    if (usable < HDR)
        return;

    block *b = (block *)first;
    b->size = usable - HDR;
    b->next = NULL;
    g_free_head = b;
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    if (!g_ready || size == 0)
        return NULL;
    if (size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;
    size_t n = round_up(size, MIN_ALIGN);
    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if (cur->size >= n)
            return carve(cur, n);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!g_ready)
        return NULL;
    /* alignment must be a power of two and a multiple of sizeof(void *). */
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    if (size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;
    if (alignment < MIN_ALIGN)
        alignment = MIN_ALIGN; /* user regions are already 16-byte aligned */
    size_t n = round_up(size == 0 ? 1 : size, MIN_ALIGN);

    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if (cur->size < n)
            continue;
        uintptr_t u = (uintptr_t)user_of(cur);
        size_t slack = (size_t)((alignment - (u % alignment)) % alignment);
        /* User regions are 16-byte aligned and `alignment` is a power of
         * two >= MIN_ALIGN, so `slack` is a multiple of 16. */
        if (slack > cur->size - n)
            continue; /* aligned position plus payload do not fit */

        if (slack == 0)
            return carve(cur, n);

        size_t total = cur->size;
        list_remove(cur);

        /* Leading fragment [cur, cur + slack): a header plus, unless
         * slack == HDR, some usable bytes. The aligned block's header
         * starts exactly at cur + slack and the region ends at
         * cur + HDR + total, so the new block's usable size is
         * total - slack. */
        cur->size = slack - HDR;
        cur->next = NULL;
        release_block(cur);

        block *nb = (block *)((unsigned char *)cur + slack);
        size_t nb_total = total - slack;
        if (nb_total >= n + 2 * HDR) {
            block *rest = (block *)((unsigned char *)nb + HDR + n);
            rest->size = nb_total - HDR - n;
            rest->next = NULL;
            list_insert(rest);
            nb->size = n;
        } else {
            nb->size = nb_total;
        }
        nb->size |= 1;
        return user_of(nb);
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    if (!g_ready || ptr == NULL)
        return;
    uintptr_t p = (uintptr_t)ptr;
    if (p < (uintptr_t)g_pool || p >= (uintptr_t)g_pool_end)
        return;
    if (p % MIN_ALIGN != 0)
        return;
    block *b = block_of(ptr);
    if ((uintptr_t)b < (uintptr_t)g_pool)
        return;
    if ((b->size & 1) == 0)
        return; /* already free (double free) or not a live block */
    size_t sz = b->size & ~(size_t)1;
    if (sz > (size_t)(g_pool_end - ((unsigned char *)b + HDR)))
        return; /* header does not describe a block inside the pool */
    b->size = sz;
    release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (!g_ready)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;

    uintptr_t p = (uintptr_t)ptr;
    if (p < (uintptr_t)g_pool || p >= (uintptr_t)g_pool_end)
        return NULL;
    if (p % MIN_ALIGN != 0)
        return NULL;
    block *b = block_of(ptr);
    if ((uintptr_t)b < (uintptr_t)g_pool)
        return NULL;
    if ((b->size & 1) == 0)
        return NULL;
    size_t old = b->size & ~(size_t)1;
    if (old > (size_t)(g_pool_end - ((unsigned char *)b + HDR)))
        return NULL;

    size_t n = round_up(new_size, MIN_ALIGN);

    if (old >= n) {
        /* Small enough already: keep the pointer and hand any surplus that
         * can hold a block of its own back to the free list. */
        if (old - n >= 2 * HDR) {
            block *rest = (block *)((unsigned char *)b + HDR + n);
            rest->size = old - n - HDR;
            rest->next = NULL;
            b->size = n | 1;
            release_block(rest);
        }
        return ptr;
    }

    /* Try to grow in place by absorbing the run of free blocks that starts
     * just after this block. The block's own header is not touched until
     * the request is known to fit, and a run that turns out to be too
     * short is put back on the free list as one coalesced block, so a
     * failed realloc leaves the allocator as usable as it was. */
    unsigned char *run_start = (unsigned char *)b + HDR + old;
    size_t have = old;
    for (;;) {
        unsigned char *end = (unsigned char *)b + HDR + have;
        if (end >= g_pool_end)
            break;
        block *f = list_find_at(end);
        if (f == NULL)
            break;
        list_remove(f);
        have += HDR + f->size;
        if (have >= n) {
            /* Enough: keep exactly n and return the surplus, if useful. */
            b->size = n | 1;
            if (have - n >= 2 * HDR) {
                block *rest = (block *)((unsigned char *)b + HDR + n);
                rest->size = have - n - HDR;
                rest->next = NULL;
                release_block(rest);
            } else if (have != n) {
                b->size = have | 1; /* surplus too small to free: keep it */
            }
            return ptr;
        }
    }
    if (have != old) {
        /* Too short: put the absorbed run back, coalesced. */
        block *run = (block *)run_start;
        run->size = have - old - HDR;
        run->next = NULL;
        release_block(run);
    }

    /* Grow by moving. Nothing has been changed so far, so failure simply
     * returns NULL with the original block intact. */
    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;
    size_t copy = old < new_size ? old : new_size;
    if (copy != 0)
        memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
