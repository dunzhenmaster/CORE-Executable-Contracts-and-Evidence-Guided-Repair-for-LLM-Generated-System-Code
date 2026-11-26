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
static size_t g_pool_bytes;
static block *g_free_head;
static block *g_first;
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

/* The pool is a contiguous sequence of blocks (header + usable bytes)
 * from g_first to the pool end: every split, carve and coalesce keeps
 * that invariant. Walk it to verify that `p` is the user address of a
 * real block, so interior or forged pointers are rejected. */
static block *block_at_user(unsigned char *p)
{
    if (!g_ready || p == NULL)
        return NULL;
    if (p < g_pool + HDR || p >= g_pool + g_pool_bytes)
        return NULL;
    if ((uintptr_t)p % MIN_ALIGN != 0)
        return NULL;
    unsigned char *end = g_pool + g_pool_bytes;
    for (block *cur = g_first; cur != NULL;) {
        unsigned char *u = (unsigned char *)cur + HDR;
        if (u == p)
            return cur;
        if (u > p)
            return NULL;
        size_t sz = cur->size & ~(size_t)1;
        unsigned char *next = (unsigned char *)cur + HDR + sz;
        if (next >= end)
            return NULL;
        cur = (block *)next;
    }
    return NULL;
}

/* Carve `n` (a multiple of 16) bytes out of free block `b` (on the free
 * list, b->size >= n) and return the user pointer. The remainder, if
 * large enough to hold a header, stays on the free list. */
static void *carve(block *b, size_t n)
{
    list_remove(b);
    if (b->size - n >= HDR) {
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
    g_pool_bytes = pool_bytes;
    g_free_head = NULL;
    g_first = NULL;
    g_ready = 0;
    if (g_pool == NULL || g_pool_bytes < HDR)
        return;

    /* Place the first header so its user region is 16-byte aligned. */
    uintptr_t base = (uintptr_t)g_pool;
    uintptr_t first = align_addr(base + HDR, MIN_ALIGN) - HDR;
    size_t pad = (size_t)(first - base);
    size_t usable = g_pool_bytes - pad;
    if (usable < HDR)
        return;

    block *b = (block *)first;
    b->size = usable - HDR;
    b->next = NULL;
    g_free_head = b;
    g_first = b;
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    if (!g_ready)
        return NULL;
    if (size == 0)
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
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    if (size == 0)
        return NULL;
    if (alignment < MIN_ALIGN)
        alignment = MIN_ALIGN;
    if (size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;
    size_t n = round_up(size, MIN_ALIGN);

    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        uintptr_t u = (uintptr_t)user_of(cur);
        size_t slack = (size_t)((alignment - (u % alignment)) % alignment);
        /* User regions are 16-byte aligned and `alignment` is a power of
         * two >= 16, so slack is a multiple of 16: 0 or >= 16. Compare
         * by subtraction so huge alignments cannot overflow the check.
         * The new header lives inside the old usable area, so the new
         * block's usable size is exactly cur->size - slack. */
        if (cur->size < slack || cur->size - slack < n)
            continue;

        if (slack == 0)
            return carve(cur, n);

        size_t total = cur->size;
        list_remove(cur);
        cur->size = slack - HDR; /* 0 or a multiple of 16 */
        /* Keep the leading fragment on the free list even when its
         * usable size is 0, so it can be coalesced back later. */
        cur->next = NULL;
        list_insert(cur);

        block *nb = (block *)((unsigned char *)cur + slack);
        nb->size = total - slack;
        nb->next = NULL;
        if (nb->size - n >= HDR) {
            block *rest = (block *)((unsigned char *)nb + HDR + n);
            rest->size = nb->size - HDR - n;
            rest->next = NULL;
            list_insert(rest);
            nb->size = n;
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
    block *b = block_at_user((unsigned char *)ptr);
    if (b == NULL)
        return;
    if ((b->size & 1) == 0)
        return; /* already free (or invalid) */
    b->size &= ~(size_t)1;

    /* Absorb the free block immediately after us. */
    unsigned char *end = (unsigned char *)b + HDR + b->size;
    if (end < g_pool + g_pool_bytes) {
        block *nxt = list_find_at(end);
        if (nxt != NULL) {
            list_remove(nxt);
            b->size += HDR + nxt->size;
        }
    }

    /* Absorb into the free block immediately before us. */
    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        if ((unsigned char *)cur + HDR + cur->size == (unsigned char *)b) {
            cur->size += HDR + b->size;
            return; /* merged into `cur`; nothing else to insert */
        }
    }
    list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_ready)
        return NULL;
    if (new_size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;
    size_t n = round_up(new_size, MIN_ALIGN);

    block *b = block_at_user((unsigned char *)ptr);
    if (b == NULL)
        return NULL;
    if ((b->size & 1) == 0)
        return NULL;

    size_t old = b->size & ~(size_t)1;
    if (old >= n)
        return ptr;

    /* Probe whether absorbing the following free blocks would reach `n`,
     * without touching the free list: a failed realloc must leave the
     * original block and the whole free list exactly as they were. */
    size_t have = old;
    while (have < n) {
        unsigned char *end = (unsigned char *)b + HDR + have;
        if (end >= g_pool + g_pool_bytes)
            break;
        block *f = list_find_at(end);
        if (f == NULL)
            break;
        have += HDR + f->size;
    }
    if (have >= n) {
        /* Commit: only now remove the absorbed blocks from the list. */
        size_t off = old;
        while (off < have) {
            block *f = list_find_at((unsigned char *)b + HDR + off);
            list_remove(f);
            off += HDR + f->size;
        }
        b->size = have | 1;
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (np == NULL)
        return NULL;
    size_t copy = old < new_size ? old : new_size;
    if (copy != 0)
        memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
