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
    if (size == 0) return NULL;              /* zero-size request fails */
    need = round16(size);
    if (need < size) return NULL;            /* overflow                */
    if (need < MINP) need = MINP;
    return alloc_raw(need);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t need, slack, s1, cap;
    char *q, *al, *base_end;
    hdr *h, *n;

    if (g_lo == NULL) return NULL;
    if (size == 0) return NULL;                     /* zero-size request   */
    if (alignment == 0) return NULL;                /* invalid alignment   */
    if (alignment & (alignment - 1)) return NULL;   /* not a power of two  */
    if (alignment % sizeof(void *) != 0) return NULL; /* not a multiple of sizeof(void*) */
    if (alignment <= ALIGN) return allocator_malloc(size);
    if (alignment > (size_t)((char *)g_hi - (char *)g_lo)) return NULL;

    need = round16(size);
    if (need < size) return NULL;
    if (need < MINP) need = MINP;

    /* Oversized block: carve an exactly aligned block out of it. The
     * prefix before the aligned block and the tail after it are freed
     * back to the pool. Worst case the alignment padding consumes
     * < (g_hdrsz + FTR + MINP) + alignment bytes, so this slack always
     * leaves room for the requested payload plus a splittable tail. */
    slack = alignment + 4u * (g_hdrsz + FTR) + 64u;
    if (slack > (size_t)-1 - need) return NULL;

    q = (char *)alloc_raw(need + slack);
    if (q == NULL) return NULL;

    h = (hdr *)(q - g_hdrsz);
    base_end = q + bsize(h);

    al = (char *)(((uintptr_t)q + alignment - 1) & ~(uintptr_t)(alignment - 1));
    while ((size_t)(al - q) < g_hdrsz + FTR + MINP) al += alignment;

    s1  = (size_t)(al - q) - g_hdrsz - FTR;      /* prefix payload size   */
    cap = (size_t)(base_end - al);               /* capacity for n payload*/

    /* Prefix block [h, n): mark allocated, then free it (coalesces left). */
    set_size(h, s1, 1);
    write_ftr(h);

    n = (hdr *)(al - g_hdrsz);
    if (cap - need >= g_hdrsz + FTR + MINP) {
        size_t t = cap - need - g_hdrsz - FTR;
        hdr *r = (hdr *)(al + need + FTR);
        set_size(n, need, 1);
        write_ftr(n);
        set_size(r, t, 0);
        insert_free(r);          /* may right-coalesce past the old block */
    } else {
        set_size(n, cap, 1);
        write_ftr(n);
    }

    allocator_free(q);           /* prefix goes back to the free list     */
    return al;
}

void allocator_free(void *ptr) {
    hdr *h;
    size_t s;

    if (ptr == NULL || g_lo == NULL) return;

    h = (hdr *)((char *)ptr - g_hdrsz);
    if (!(h->size_flag & 1)) return;   /* block not live (double free): no-op */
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
    if (!(h->size_flag & 1)) return NULL;  /* stale pointer (not live): fail safely */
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
