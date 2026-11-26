/*
 * allocator.c - self-contained first-fit free-list allocator over a
 * caller-provided pool. No use of the system allocator anywhere.
 *
 * Block layout (physically contiguous blocks in one pool):
 *
 *   [ header | payload ... | footer ]  [ header | payload ... | footer ] ...
 *
 *   header : size_flag (payload size | used bit), freelist next/prev links
 *            (meaningful only while the block is free)
 *   footer : 16-byte region whose first size_t mirrors size_flag
 *
 * Payload sizes are multiples of 16; header size is rounded up to a
 * multiple of 16, so every payload pointer is 16-byte aligned. The footer
 * of the physically previous block enables O(1) left-coalescing on free;
 * the header of the next block enables right-coalescing.
 */

#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ALIGN 16u           /* minimum alignment of returned pointers      */
#define FTR   16u           /* footer region size                          */
#define MINP  16u           /* minimum payload size                        */

typedef struct hdr {
    size_t      size_flag;  /* payload size in bytes; bit0 = block in use  */
    struct hdr *next;       /* free-list links (free blocks only)          */
    struct hdr *prev;
} hdr;

static hdr    *g_free;      /* head of the doubly-linked free list         */
static hdr    *g_lo;        /* first block header                          */
static hdr    *g_hi;        /* one past the last usable pool byte          */
static size_t  g_hdrsz;     /* sizeof(hdr) rounded up to a multiple of 16  */

static size_t round16(size_t n) {
    return (n + (size_t)ALIGN - 1) & ~((size_t)ALIGN - 1);
}

static size_t bsize(const hdr *h) {
    return h->size_flag & ~(size_t)1;
}

static void set_size(hdr *h, size_t size, int used) {
    h->size_flag = size | (used ? (size_t)1 : (size_t)0);
}

static void write_ftr(const hdr *h) {
    *(size_t *)((char *)h + g_hdrsz + bsize(h)) = h->size_flag;
}

/* True if the physically next block exists (real blocks are at least
 * g_hdrsz + FTR + MINP bytes, so this never mistakes slack for a block). */
static int has_successor(const hdr *h) {
    char *nh = (char *)h + g_hdrsz + FTR + bsize(h);
    return (size_t)((char *)g_hi - nh) >= g_hdrsz + FTR + MINP;
}

static void remove_free(hdr *h) {
    if (h->prev) h->prev->next = h->next;
    else         g_free = h->next;
    if (h->next) h->next->prev = h->prev;
    h->next = h->prev = NULL;
}

/* Mark h free, coalesce with the physically next block if it is free,
 * write the footer, and push h onto the free list. */
static void insert_free(hdr *h) {
    if (has_successor(h)) {
        hdr *n = (hdr *)((char *)h + g_hdrsz + FTR + bsize(h));
        if (!(n->size_flag & 1)) {
            remove_free(n);
            set_size(h, bsize(h) + g_hdrsz + FTR + bsize(n), 0);
        }
    }
    write_ftr(h);
    h->prev = NULL;
    h->next = g_free;
    if (g_free) g_free->prev = h;
    g_free = h;
}

/* First-fit allocation of a block whose payload is exactly `need`
 * (already rounded to 16 and >= MINP). Splits oversized free blocks. */
static void *alloc_raw(size_t need) {
    hdr *h;
    for (h = g_free; h != NULL; h = h->next) {
        size_t s = bsize(h);
        if (s < need) continue;
        remove_free(h);
        if (s - need >= g_hdrsz + FTR + MINP) {
            size_t rem = s - need - g_hdrsz - FTR;
            hdr *r = (hdr *)((char *)h + g_hdrsz + FTR + need);
            set_size(h, need, 1);
            write_ftr(h);
            set_size(r, rem, 0);
            insert_free(r);      /* may right-coalesce with the successor */
        } else {
            set_size(h, s, 1);
            write_ftr(h);
        }
        return (char *)h + g_hdrsz;
    }
    return NULL;
}

/* First-fit allocation of an exactly `need`-byte payload whose address is
 * aligned to `alignment` (a power of two greater than ALIGN), carved out of
 * a free block.  The fit is checked against every free block, so a request
 * is refused only when no free block can host it.  Any space before the
 * aligned payload is returned to the free list, and a tail large enough to
 * hold a real block is split off and freed; a smaller tail is absorbed into
 * the allocated block so that no unusable sliver is left behind. */
static void *alloc_aligned_raw(size_t need, size_t alignment) {
    const size_t pre_min = g_hdrsz + FTR + MINP;   /* min real block size */
    hdr *h;

    for (h = g_free; h != NULL; h = h->next) {
        size_t cap = bsize(h);
        size_t prefix, s1, leftover, t;
        uintptr_t mask, addr, down;
        char *q, *al;
        hdr *n, *r;

        if (cap < need) continue;

        /* Distance from the block's payload start up to the next aligned
         * address, without overflowing for huge alignments. */
        q = (char *)h + g_hdrsz;
        mask = (uintptr_t)alignment - 1u;
        addr = (uintptr_t)q;
        down = addr & ~mask;
        prefix = (size_t)(addr - down);
        if (prefix != 0) {
            prefix = alignment - prefix;
            /* A non-empty prefix must be a usable block of its own. */
            if (prefix < pre_min) prefix += alignment;
        }
        if (prefix > cap || cap - prefix < need) continue;

        remove_free(h);
        al = q + prefix;

        if (prefix == 0) {
            n = h;                       /* payload already aligned */
        } else {
            s1 = prefix - g_hdrsz - FTR;
            set_size(h, s1, 0);          /* prefix block, freed below */
            n = (hdr *)(al - g_hdrsz);
        }

        leftover = cap - prefix - need;
        if (leftover >= pre_min) {
            t = leftover - g_hdrsz - FTR;
            set_size(n, need, 1);
            write_ftr(n);
            r = (hdr *)(al + need + FTR);
            set_size(r, t, 0);
            insert_free(r);              /* may coalesce to the right */
        } else {
            set_size(n, need + leftover, 1);
            write_ftr(n);
        }

        if (prefix != 0) insert_free(h); /* n is in use: no right merge */
        return al;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_free = NULL;
    g_lo = NULL;
    g_hi = NULL;
    g_hdrsz = (sizeof(hdr) + (size_t)ALIGN - 1) & ~((size_t)ALIGN - 1);

    if (pool == NULL || pool_bytes < g_hdrsz + FTR + MINP) return;

    uintptr_t lo = ((uintptr_t)pool + (ALIGN - 1)) & ~(uintptr_t)(ALIGN - 1);
    uintptr_t hi = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(ALIGN - 1);
    if (hi < lo + g_hdrsz + FTR + MINP) return;

    g_lo = (hdr *)lo;
    g_hi = (hdr *)hi;
    {
        size_t s = ((size_t)(hi - lo) - g_hdrsz - FTR) & ~((size_t)ALIGN - 1);
        hdr *h = g_lo;
        set_size(h, s, 0);
        insert_free(h);
    }
}

void *allocator_malloc(size_t size) {
    size_t need;
    if (g_lo == NULL) return NULL;
    if (size == 0) return NULL;              /* zero-size request       */
    need = round16(size);
    if (need < size) return NULL;            /* overflow                */
    if (need < MINP) need = MINP;
    return alloc_raw(need);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t need;

    if (g_lo == NULL) return NULL;
    if (alignment == 0) return NULL;
    if (alignment & (alignment - 1)) return NULL;   /* not a power of two */
    /* Must be a multiple of sizeof(void*); this also rejects 1, 2 and 4. */
    if (alignment < sizeof(void *) || alignment % sizeof(void *) != 0)
        return NULL;
    if (size == 0) return NULL;                     /* zero-size request  */

    need = round16(size);
    if (need < size) return NULL;                   /* overflow           */
    if (need < MINP) need = MINP;

    if (alignment <= ALIGN) return alloc_raw(need);

    return alloc_aligned_raw(need, alignment);
}

void allocator_free(void *ptr) {
    hdr *h;
    size_t s;

    if (ptr == NULL || g_lo == NULL) return;

    h = (hdr *)((char *)ptr - g_hdrsz);
    s = bsize(h);

    /* Left-coalesce via the previous block's footer. */
    if ((char *)h != (char *)g_lo) {
        size_t *lf = (size_t *)((char *)h - FTR);
        if (!(*lf & 1)) {
            size_t ls = *lf;
            hdr *left = (hdr *)((char *)h - FTR - ls - g_hdrsz);
            remove_free(left);
            set_size(left, ls + g_hdrsz + FTR + s, 0);
            h = left;
            s = bsize(h);
        }
    }

    set_size(h, s, 0);
    insert_free(h);              /* right-coalesce, footer, list insert   */
}

void *allocator_realloc(void *ptr, size_t new_size) {
    hdr *h;
    size_t s, need;
    void *np;

    if (ptr == NULL) return allocator_malloc(new_size);
    if (g_lo == NULL) return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    h = (hdr *)((char *)ptr - g_hdrsz);
    s = bsize(h);
    need = round16(new_size);
    if (need < new_size) return NULL;
    if (need < MINP) need = MINP;

    if (need <= s) {
        /* Shrink (or same size): return the tail of the block to the pool. */
        if (s - need >= g_hdrsz + FTR + MINP) {
            size_t rem = s - need - g_hdrsz - FTR;
            hdr *r = (hdr *)((char *)h + g_hdrsz + FTR + need);
            set_size(h, need, 1);
            write_ftr(h);
            set_size(r, rem, 0);
            insert_free(r);
        }
        return ptr;
    }

    /* Grow: allocate a new block, copy, release the old one. */
    np = alloc_raw(need);
    if (np == NULL) return NULL;
    memcpy(np, ptr, s < new_size ? s : new_size);
    allocator_free(ptr);
    return np;
}
