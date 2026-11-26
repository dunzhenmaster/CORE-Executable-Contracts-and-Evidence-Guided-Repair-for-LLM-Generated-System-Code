/*
 * allocator.c — self-contained allocator over a fixed caller-provided pool.
 *
 * Design: first fit over a doubly linked chain of blocks that tile the
 * pool exactly.  Every block carries a fixed-size header immediately
 * before its payload, so freeing only needs the payload pointer.  Free
 * blocks are eagerly coalesced with both neighbours, hence no two free
 * blocks are ever adjacent.  All bookkeeping lives in the pool itself
 * plus two fixed statics below; the system allocator is never touched.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define POOL_ALIGN  ((size_t)16)               /* alignment every payload gets */
#define ALLOC_MAGIC ((size_t)0xA110CA7Eu)
#define USED_FLAG   ((size_t)1)

typedef struct block {
    size_t        size;    /* payload capacity in bytes, multiple of POOL_ALIGN */
    size_t        magic;   /* ALLOC_MAGIC (free) or ALLOC_MAGIC | USED_FLAG (live) */
    struct block *prev;    /* neighbouring block at lower addresses */
    struct block *next;    /* neighbouring block at higher addresses */
} block_t;

#define HDR_SIZE (((sizeof(block_t)) + (POOL_ALIGN - 1)) / POOL_ALIGN * POOL_ALIGN)

static block_t *g_blocks;   /* first block of the pool, NULL until init */
static int      g_ready;

static unsigned char *payload_of(block_t *b)
{
    return (unsigned char *)b + HDR_SIZE;
}

static block_t *header_of(void *ptr)
{
    return (block_t *)(void *)((unsigned char *)ptr - HDR_SIZE);
}

static int round_up_size(size_t size, size_t *out)
{
    if (size == 0) {
        size = 1;                       /* every block keeps a usable payload */
    }
    if (size > SIZE_MAX - (POOL_ALIGN - 1)) {
        return 0;
    }
    *out = (size + (POOL_ALIGN - 1)) & ~(POOL_ALIGN - 1);
    return 1;
}

static unsigned char *align_up(unsigned char *p, size_t alignment)
{
    uintptr_t v = (uintptr_t)p;
    v = (v + (uintptr_t)alignment - 1) & ~((uintptr_t)alignment - 1);
    return (unsigned char *)v;
}

/* Mark b free and merge it with free neighbours on either side. */
static void release_block(block_t *b)
{
    b->magic = ALLOC_MAGIC;
    for (;;) {
        block_t *n = b->next;
        if (n == NULL || n->magic != ALLOC_MAGIC) {
            break;
        }
        b->size += HDR_SIZE + n->size;
        b->next = n->next;
        if (n->next != NULL) {
            n->next->prev = b;
        }
    }
    for (;;) {
        block_t *p = b->prev;
        if (p == NULL || p->magic != ALLOC_MAGIC) {
            break;
        }
        p->size += HDR_SIZE + b->size;
        p->next = b->next;
        if (b->next != NULL) {
            b->next->prev = p;
        }
        b = p;
    }
}

/*
 * b is live and holds at least `rounded` bytes.  Carve the surplus beyond
 * `rounded` into a free block when it is large enough to be useful; the
 * odd few bytes stay as internal slack so the pool stays fully tiled.
 */
static void split_tail(block_t *b, size_t rounded)
{
    size_t excess = b->size - rounded;

    if (excess < HDR_SIZE + POOL_ALIGN) {
        return;
    }
    block_t *t = (block_t *)(void *)(payload_of(b) + rounded);
    t->magic = ALLOC_MAGIC;
    t->size = excess - HDR_SIZE;
    t->prev = b;
    t->next = b->next;
    if (t->next != NULL) {
        t->next->prev = t;
    }
    b->next = t;
    b->size = rounded;
    release_block(t);
}

static void *carve_plain(block_t *b, size_t rounded)
{
    b->magic = ALLOC_MAGIC | USED_FLAG;
    split_tail(b, rounded);
    return payload_of(b);
}

/*
 * Carve an allocation whose payload starts at a multiple of `alignment`
 * (which is > POOL_ALIGN here).  A block's payload always sits right
 * after its header, so the header is placed at the first position that
 * makes the payload aligned; the bytes before it become a (possibly
 * zero-capacity) free block, the bytes past the requested size become a
 * free tail.  The caller guaranteed the block is big enough for the
 * worst-case header shift.
 */
static void *carve_aligned(block_t *b, size_t rounded, size_t alignment)
{
    unsigned char *fh = (unsigned char *)b;
    size_t fend = (size_t)(uintptr_t)fh + HDR_SIZE + b->size;
    unsigned char *p = align_up(fh + HDR_SIZE, alignment);
    block_t *a;

    if ((size_t)(uintptr_t)p == (size_t)(uintptr_t)fh + HDR_SIZE) {
        a = b;                                  /* payload already aligned */
    } else {
        while ((size_t)(uintptr_t)p < (size_t)(uintptr_t)fh + 2 * HDR_SIZE) {
            p += alignment;                     /* leave room for a front block */
        }
        b->size = (size_t)(uintptr_t)p - (size_t)(uintptr_t)fh - 2 * HDR_SIZE;
        a = (block_t *)(void *)(p - HDR_SIZE);
        a->magic = ALLOC_MAGIC;
        a->prev = b;
        a->next = b->next;
        if (a->next != NULL) {
            a->next->prev = a;
        }
        b->next = a;
    }
    a->magic = ALLOC_MAGIC | USED_FLAG;
    a->size = rounded;
    size_t rem = fend - ((size_t)(uintptr_t)p + rounded);
    if (rem >= HDR_SIZE + POOL_ALIGN) {
        block_t *t = (block_t *)(void *)(p + rounded);
        t->magic = ALLOC_MAGIC;
        t->size = rem - HDR_SIZE;
        t->prev = a;
        t->next = a->next;
        if (t->next != NULL) {
            t->next->prev = t;
        }
        a->next = t;
        release_block(t);
    } else {
        a->size = rounded + rem;                /* absorb the tiny remainder */
    }
    return p;
}

static void *alloc_blocks(size_t rounded, size_t alignment)
{
    size_t need = rounded;

    if (!g_ready) {
        return NULL;
    }
    if (alignment > POOL_ALIGN) {
        need = rounded + 2 * HDR_SIZE + 2 * alignment + POOL_ALIGN;
        if (need < rounded) {
            return NULL;
        }
    }
    for (block_t *b = g_blocks; b != NULL; b = b->next) {
        if (b->magic != ALLOC_MAGIC || b->size < need) {
            continue;
        }
        if (alignment > POOL_ALIGN) {
            return carve_aligned(b, rounded, alignment);
        }
        return carve_plain(b, rounded);
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_blocks = NULL;
    g_ready = 0;
    if (pool == NULL) {
        return;
    }
    uintptr_t start = (uintptr_t)pool;
    if (start > UINTPTR_MAX - pool_bytes) {
        return;
    }
    uintptr_t end = (start + pool_bytes) & ~((uintptr_t)POOL_ALIGN - 1);
    uintptr_t base = (start + (POOL_ALIGN - 1)) & ~((uintptr_t)POOL_ALIGN - 1);
    if (base > end || end - base < HDR_SIZE + POOL_ALIGN) {
        return;                                 /* too small to be useful */
    }
    block_t *b = (block_t *)(void *)base;
    b->size = (size_t)(end - base) - HDR_SIZE;
    b->magic = ALLOC_MAGIC;
    b->prev = NULL;
    b->next = NULL;
    g_blocks = b;
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    size_t rounded;

    if (!round_up_size(size, &rounded)) {
        return NULL;
    }
    return alloc_blocks(rounded, POOL_ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t rounded;

    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL;                            /* alignment must be 2^n */
    }
    if (!round_up_size(size, &rounded)) {
        return NULL;
    }
    if (alignment > POOL_ALIGN) {
        if (alignment > SIZE_MAX / 2) {
            return NULL;
        }
        if (rounded > SIZE_MAX - 2 * HDR_SIZE - 2 * alignment - POOL_ALIGN) {
            return NULL;
        }
        return alloc_blocks(rounded, alignment);
    }
    return alloc_blocks(rounded, POOL_ALIGN);
}

void allocator_free(void *ptr)
{
    block_t *b;

    if (ptr == NULL || !g_ready) {
        return;
    }
    b = header_of(ptr);
    if (b->magic != (ALLOC_MAGIC | USED_FLAG)) {
        return;                                 /* not a live block of ours */
    }
    release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block_t *b;
    size_t needed;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (!g_ready) {
        return NULL;
    }
    b = header_of(ptr);
    if (b->magic != (ALLOC_MAGIC | USED_FLAG)) {
        return NULL;
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!round_up_size(new_size, &needed)) {
        return NULL;
    }
    if (needed <= b->size) {
        split_tail(b, needed);                  /* shrink, return the tail */
        return ptr;
    }
    while (b->size < needed && b->next != NULL && b->next->magic == ALLOC_MAGIC) {
        block_t *n = b->next;                   /* grow in place */
        b->size += HDR_SIZE + n->size;
        b->next = n->next;
        if (n->next != NULL) {
            n->next->prev = b;
        }
    }
    if (b->size >= needed) {
        split_tail(b, needed);
        return ptr;
    }
    void *np = allocator_malloc(new_size);      /* relocate */
    if (np == NULL) {
        return NULL;
    }
    memcpy(np, ptr, b->size < needed ? b->size : needed);
    allocator_free(ptr);
    return np;
}
