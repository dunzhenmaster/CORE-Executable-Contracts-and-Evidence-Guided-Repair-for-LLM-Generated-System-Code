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

/* Carve `n` (a multiple of 16) bytes out of free block `b` (on the free
 * list) and return the user pointer. The remainder, if large enough to
 * hold a header, stays on the free list. */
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
    g_ready = 0;
    if (g_pool == NULL || g_pool_bytes < HDR)
        return;

    /* Place the first header so its user region is 16-byte aligned. */
    uintptr_t base = (uintptr_t)g_pool;
    if (g_pool_bytes > UINTPTR_MAX - base ||
        base > UINTPTR_MAX - HDR - (MIN_ALIGN - 1))
        return;
    uintptr_t first = align_addr(base + HDR, MIN_ALIGN) - HDR;
    size_t pad = (size_t)(first - base);
    if (pad > g_pool_bytes)
        return;
    size_t usable = (g_pool_bytes - pad) & ~(size_t)(MIN_ALIGN - 1);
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
    if (!g_ready || size == 0)
        return NULL;
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < MIN_ALIGN)
        alignment = MIN_ALIGN;
    if (size > ((size_t)-1) - (MIN_ALIGN - 1))
        return NULL;
    size_t n = round_up(size, MIN_ALIGN);

    for (block *cur = g_free_head; cur != NULL; cur = cur->next) {
        uintptr_t u = (uintptr_t)user_of(cur);
        size_t slack = (size_t)((alignment - (u % alignment)) % alignment);
        /* The leading fragment consumes exactly slack bytes, including
         * its original header; even a header-only fragment must be kept. */
        if (slack > cur->size || n > cur->size - slack)
            continue;

        if (slack == 0)
            return carve(cur, n);

        size_t total = cur->size;
        list_remove(cur);
        cur->size = slack - HDR;
        list_insert(cur);

        block *nb = (block *)((unsigned char *)cur + slack);
        nb->size = total - slack;
        nb->next = NULL;
        list_insert(nb);
        return carve(nb, n);
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    if (!g_ready || ptr == NULL)
        return;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_pool || p >= g_pool + g_pool_bytes)
        return;
    if ((uintptr_t)p % MIN_ALIGN != 0)
        return;
    block *b = block_of(p);
    if ((unsigned char *)b < g_pool)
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

    unsigned char *p = (unsigned char *)ptr;
    if (p < g_pool || p >= g_pool + g_pool_bytes)
        return NULL;
    if ((uintptr_t)p % MIN_ALIGN != 0)
        return NULL;
    block *b = block_of(p);
    if ((unsigned char *)b < g_pool)
        return NULL;
    if ((b->size & 1) == 0)
        return NULL;

    size_t old = b->size & ~(size_t)1;
    if (old >= n)
        return ptr;

    /* Inspect adjacent free space without consuming it: a failed realloc
     * must leave both the original allocation and the free list intact. */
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
        size_t used = old;
        while (used < have) {
            block *f = list_find_at((unsigned char *)b + HDR + used);
            used += HDR + f->size;
            list_remove(f);
        }
        b->size = have;
        list_insert(b);
        return carve(b, n);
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
