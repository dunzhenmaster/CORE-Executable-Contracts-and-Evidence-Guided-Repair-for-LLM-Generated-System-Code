/*
 * Fixed-pool allocator.
 *
 * Layout: the pool is carved into contiguous blocks. Every block starts
 * with a header that records its payload size, its physical neighbours
 * (for coalescing) and a magic/used tag. Free blocks are threaded on a
 * singly linked LIFO free list through their headers; allocation is
 * first fit; freeing coalesces with free physical neighbours.
 *
 * All bookkeeping lives inside the pool (headers) plus a handful of
 * fixed statics. No system allocator is used.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "allocator.h"

#define ALIGNMENT ((size_t)16)
#define ALIGN_UP(x) (((x) + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1))
#define PTR_ALIGN_UP(p, a) \
    ((unsigned char *)(((uintptr_t)(p) + (uintptr_t)((a)-1)) & ~((uintptr_t)(a)-1)))

#define MAGIC_ALLOC ((size_t)0xA110CA7E1E0C1A5DULL)
#define MAGIC_FREE  ((size_t)0xF7EE81C0F0E28E0DULL)
#define MAGIC_EPI   ((size_t)0xE911C0DEE911C0DEULL)

typedef struct hdr {
    struct hdr *prev_phys; /* physically previous block, NULL for first */
    struct hdr *next_phys; /* physically next block, or the epilogue */
    struct hdr *free_next; /* free-list link, meaningful only while free */
    size_t size;           /* payload bytes, multiple of ALIGNMENT */
    size_t magic;
    size_t used;           /* 1 = allocated, 0 = free */
} hdr_t;

/* Header size rounded up so every payload stays ALIGNMENT-aligned. */
#define HDR_SIZE ((sizeof(hdr_t) + (ALIGNMENT - 1)) & ~(size_t)(ALIGNMENT - 1))

static unsigned char *g_lo;    /* aligned pool start (first header) */
static unsigned char *g_hi;    /* one past aligned pool end */
static hdr_t *g_epilogue;      /* sentinel block at pool end */
static hdr_t *g_free_head;     /* singly linked free list, LIFO */
static size_t g_span;          /* g_hi - g_lo */
static int g_ready;

/* ------------------------------------------------------------------ */
/* free list helpers                                                   */

static void fl_push(hdr_t *b) {
    b->free_next = g_free_head;
    g_free_head = b;
}

static void fl_remove(hdr_t *b) {
    hdr_t **pp = &g_free_head;
    while (*pp) {
        if (*pp == b) {
            *pp = b->free_next;
            b->free_next = NULL;
            return;
        }
        pp = &(*pp)->free_next;
    }
}

/* ------------------------------------------------------------------ */
/* block carving                                                       */

/*
 * h is an allocated (or freshly carved) block whose header lies at h and
 * whose payload capacity is h->size. If more than `asize` bytes are
 * available and the remainder can hold a header, split the tail off as a
 * new free block pushed on the free list.
 */
static void split_tail(hdr_t *h, size_t asize) {
    size_t leftover = h->size - asize; /* caller guarantees h->size >= asize */
    hdr_t *nn = h->next_phys;
    if (leftover >= HDR_SIZE) {
        hdr_t *t = (hdr_t *)((unsigned char *)h + HDR_SIZE + asize);
        t->prev_phys = h;
        t->next_phys = nn;
        t->free_next = NULL;
        t->size = leftover - HDR_SIZE;
        t->magic = MAGIC_FREE;
        t->used = 0;
        h->size = asize;
        h->next_phys = t;
        nn->prev_phys = t;
        fl_push(t);
    }
    /* otherwise keep the slack inside h */
}

/*
 * Turn free block f into an allocated block of `asize` payload bytes
 * whose payload starts alignment-aligned. `nb` is the header chosen for
 * the allocated block: either f itself, or a point strictly inside f
 * computed by find_and_carve (over-aligned case) with nb - f >= HDR_SIZE
 * so the skipped front part forms a valid free block that stays on the
 * free list.
 */
static void *finish_alloc(hdr_t *f, hdr_t *nb, size_t asize) {
    hdr_t *nn = f->next_phys;
    if (nb != f) {
        /* f shrinks into a front free block; it stays on the free list */
        /* byte difference, not hdr_t units: nb-f is in sizeof(hdr_t) steps */
        f->size = (size_t)((unsigned char *)nb - (unsigned char *)f) - HDR_SIZE;
        f->next_phys = nb;
        nb->prev_phys = f; /* only now does f become nb's physical predecessor */
    } else {
        fl_remove(f);
    }
    nb->next_phys = nn;
    nb->size = (size_t)((unsigned char *)nn - (unsigned char *)nb) - HDR_SIZE;
    nb->used = 1;
    nb->magic = MAGIC_ALLOC;
    nb->free_next = NULL;
    nn->prev_phys = nb;
    split_tail(nb, asize);
    return (unsigned char *)nb + HDR_SIZE;
}

static void *find_and_carve(size_t asize, size_t alignment) {
    for (hdr_t *f = g_free_head; f; f = f->free_next) {
        if (alignment <= ALIGNMENT) {
            /* payloads are ALIGNMENT-aligned by construction */
            if (f->size >= asize)
                return finish_alloc(f, f, asize);
        } else {
            unsigned char *p0 = (unsigned char *)f + HDR_SIZE;
            unsigned char *p1 = PTR_ALIGN_UP(p0, alignment);
            size_t slack = (size_t)(p1 - p0);
            while (slack > 0 && slack < HDR_SIZE) {
                /* payload must start after a full header: push it up */
                p1 += alignment;
                slack = (size_t)(p1 - p0);
            }
            /* nb sits HDR_SIZE before the aligned payload */
            hdr_t *nb = (hdr_t *)(p1 - HDR_SIZE);
            /* total front region is `slack` bytes: header + (slack-HDR_SIZE) payload */
            if (slack <= f->size && f->size - slack >= asize)
                return finish_alloc(f, nb, asize);
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */

void allocator_init(void *pool, size_t pool_bytes) {
    g_ready = 0;
    g_free_head = NULL;
    g_epilogue = NULL;
    g_lo = g_hi = NULL;
    g_span = 0;
    if (!pool)
        return;
    unsigned char *lo = PTR_ALIGN_UP(pool, ALIGNMENT);
    unsigned char *end = (unsigned char *)pool + pool_bytes;
    /* round the pool end down to the pool alignment */
    unsigned char *hi = (unsigned char *)((uintptr_t)end & ~((uintptr_t)ALIGNMENT - 1));
    if (hi <= lo || (size_t)(hi - lo) < 2 * HDR_SIZE)
        return;
    g_epilogue = (hdr_t *)(hi - HDR_SIZE);
    hdr_t *first = (hdr_t *)lo;
    first->prev_phys = NULL;
    first->next_phys = g_epilogue;
    first->free_next = NULL;
    first->size = (size_t)((unsigned char *)g_epilogue - lo) - HDR_SIZE;
    first->magic = MAGIC_FREE;
    first->used = 0;
    g_epilogue->prev_phys = first;
    g_epilogue->next_phys = NULL;
    g_epilogue->size = 0;
    g_epilogue->magic = MAGIC_EPI;
    g_epilogue->used = 1;
    g_epilogue->free_next = NULL;
    g_lo = lo;
    g_hi = hi;
    g_span = (size_t)(hi - lo);
    g_free_head = first;
    g_ready = 1;
}

void *allocator_malloc(size_t size) {
    if (!g_ready || size > g_span)
        return NULL;
    size_t asize = ALIGN_UP(size);
    if (asize < size) /* overflow guard */
        return NULL;
    return find_and_carve(asize, ALIGNMENT);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_ready)
        return NULL;
    if (alignment == 0)
        alignment = 1;
    if (alignment > ALIGNMENT) {
        if (alignment & (alignment - 1)) /* must be a power of two */
            return NULL;
        if (alignment > g_span)
            return NULL;
    }
    if (size > g_span)
        return NULL;
    size_t asize = ALIGN_UP(size);
    if (asize < size)
        return NULL;
    return find_and_carve(asize, alignment);
}

void allocator_free(void *ptr) {
    if (!g_ready || !ptr)
        return;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_lo + HDR_SIZE || p > (unsigned char *)g_epilogue)
        return;
    hdr_t *h = (hdr_t *)(p - HDR_SIZE);
    if (h->magic != MAGIC_ALLOC || h->used != 1)
        return; /* not an live allocation: ignore */

    h->used = 0;
    h->magic = MAGIC_FREE;

    /*
     * Fully coalesce h with every physically adjacent free block. Split
     * operations (alignment carving) can create runs of adjacent free
     * blocks, so both walks must cross whole runs, pulling every absorbed
     * block off the free list. h itself was never on the list; if the
     * merged block has no free predecessor, it joins now.
     */
    hdr_t *m = h;
    hdr_t *n = h->next_phys;
    while (n != g_epilogue && n->used == 0) {
        fl_remove(n);
        m->size += HDR_SIZE + n->size;
        m->next_phys = n->next_phys;
        n->next_phys->prev_phys = m;
        n = m->next_phys;
    }
    while (m->prev_phys && m->prev_phys->used == 0) {
        hdr_t *pv = m->prev_phys;
        pv->size += HDR_SIZE + m->size;
        pv->next_phys = m->next_phys;
        m->next_phys->prev_phys = pv;
        if (m != h)
            fl_remove(m); /* m was a listed free block, now buried in pv */
        m = pv; /* pv is already on the free list and stays there */
    }
    if (m == h)
        fl_push(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!g_ready)
        return NULL;
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > g_span)
        return NULL;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_lo + HDR_SIZE || p > (unsigned char *)g_epilogue)
        return NULL;
    hdr_t *h = (hdr_t *)(p - HDR_SIZE);
    if (h->magic != MAGIC_ALLOC || h->used != 1)
        return NULL;

    size_t asize = ALIGN_UP(new_size);
    if (asize < new_size)
        return NULL;
    if (asize <= h->size) { /* shrink (or same size) in place */
        split_tail(h, asize);
        return ptr;
    }
    /* grow: try to absorb immediately following free blocks in place */
    hdr_t *n = h->next_phys;
    while (n != g_epilogue && n->used == 0 && h->size + HDR_SIZE + n->size < asize) {
        fl_remove(n);
        h->size += HDR_SIZE + n->size;
        h->next_phys = n->next_phys;
        h->next_phys->prev_phys = h;
        n = h->next_phys;
    }
    if (n != g_epilogue && n->used == 0 && h->size + HDR_SIZE + n->size >= asize) {
        fl_remove(n);
        h->size += HDR_SIZE + n->size;
        h->next_phys = n->next_phys;
        h->next_phys->prev_phys = h;
        split_tail(h, asize);
        return ptr;
    }
    /* move: allocate elsewhere, copy, free the old block */
    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL; /* original block left untouched */
    memcpy(np, ptr, h->size < new_size ? h->size : new_size);
    allocator_free(ptr);
    return np;
}
