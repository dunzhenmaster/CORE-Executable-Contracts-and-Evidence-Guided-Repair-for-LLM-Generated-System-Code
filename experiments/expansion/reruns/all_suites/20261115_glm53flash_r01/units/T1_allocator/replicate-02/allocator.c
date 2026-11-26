/*
 * Fixed-pool memory allocator.
 *
 * The pool is carved into contiguous blocks laid out as
 *   [ header region ][ payload ][ footer ]
 * Header and footer both store the total block size plus an
 * allocated/free flag (boundary tags), so free() can coalesce with both
 * neighbours in O(1). Free blocks are threaded onto a doubly linked free
 * list stored inside their payload area.
 *
 * A returned pointer normally sits right after the header region. For
 * over-aligned requests the pointer is bumped up inside the block; the
 * offset from the header region is stored in a tag word immediately
 * below the returned pointer (inside reserved header padding or the
 * alignment gap), so free()/realloc() can recover the block header.
 * First fit with immediate coalescing and block splitting.
 */

#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ALLOC_ALIGN ((size_t)16)
#define USED_MAGIC ((size_t)0xA110C8EDu)

#define ALIGN_UP(n) (((n) + (ALLOC_ALIGN - 1)) & ~(ALLOC_ALIGN - 1))

typedef struct hdr {
    size_t size; /* total block size: header region + payload + footer */
    size_t used; /* USED_MAGIC while allocated, 0 while free */
} hdr_t;

typedef struct fnode {
    struct fnode *next;
    struct fnode *prev;
} fnode_t;

/* Header region: hdr struct plus one reserved size_t slot for the
 * alignment tag word, rounded up to the allocation alignment. */
#define HDR_SIZE ALIGN_UP(sizeof(hdr_t) + sizeof(size_t))
#define FTR_SIZE ALIGN_UP(sizeof(hdr_t))
#define MIN_BLOCK (HDR_SIZE + ALLOC_ALIGN + FTR_SIZE)

static unsigned char *g_lo;
static unsigned char *g_hi;
static fnode_t *g_freelist;

static fnode_t *node_of(unsigned char *blk) {
    return (fnode_t *)(blk + HDR_SIZE);
}

static unsigned char *blk_of(fnode_t *n) {
    return (unsigned char *)n - HDR_SIZE;
}

static void set_ftr(unsigned char *blk, size_t size, size_t used) {
    hdr_t *f = (hdr_t *)(blk + size - FTR_SIZE);
    f->size = size;
    f->used = used;
}

static void make_free_block(unsigned char *blk, size_t size) {
    ((hdr_t *)blk)->size = size;
    ((hdr_t *)blk)->used = 0;
    set_ftr(blk, size, 0);
}

static void fl_push(fnode_t *n) {
    n->prev = NULL;
    n->next = g_freelist;
    if (g_freelist != NULL)
        g_freelist->prev = n;
    g_freelist = n;
}

static void fl_remove(fnode_t *n) {
    if (n->prev != NULL)
        n->prev->next = n->next;
    else
        g_freelist = n->next;
    if (n->next != NULL)
        n->next->prev = n->prev;
    n->next = NULL;
    n->prev = NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_lo = NULL;
    g_hi = NULL;
    g_freelist = NULL;
    if (pool == NULL)
        return;
    uintptr_t lo = ((uintptr_t)pool + (ALLOC_ALIGN - 1)) & ~((uintptr_t)ALLOC_ALIGN - 1);
    uintptr_t hi = ((uintptr_t)pool + pool_bytes) & ~((uintptr_t)ALLOC_ALIGN - 1);
    if (hi <= lo || (size_t)(hi - lo) < MIN_BLOCK)
        return;
    g_lo = (unsigned char *)lo;
    g_hi = (unsigned char *)hi;
    make_free_block(g_lo, (size_t)(hi - lo));
    fnode_t *n = node_of(g_lo);
    n->next = NULL;
    n->prev = NULL;
    g_freelist = n;
}

/* Try to carve an allocation out of the free block at blk. Returns the
 * payload pointer, or NULL if the block is too small. */
static void *try_alloc(unsigned char *blk, size_t span, size_t alignment) {
    hdr_t *h = (hdr_t *)blk;
    unsigned char *base = blk + HDR_SIZE;
    size_t off = 0;
    if (alignment > ALLOC_ALIGN) {
        uintptr_t aligned = ((uintptr_t)base + (alignment - 1)) & ~((uintptr_t)alignment - 1);
        off = (size_t)(aligned - (uintptr_t)base);
    }
    if (h->size < span)
        return NULL;
    if (h->size - span < HDR_SIZE + off + FTR_SIZE)
        return NULL;
    size_t total = HDR_SIZE + off + span + FTR_SIZE;
    size_t rem = h->size - total;

    fl_remove(node_of(blk));
    h->used = USED_MAGIC;
    if (rem >= MIN_BLOCK) {
        h->size = total;
        set_ftr(blk, total, USED_MAGIC);
        make_free_block(blk + total, rem);
        fl_push(node_of(blk + total));
    } else {
        set_ftr(blk, h->size, USED_MAGIC);
    }
    unsigned char *payload = base + off;
    ((size_t *)payload)[-1] = off;
    return payload;
}

static void *alloc_common(size_t size, size_t alignment) {
    if (g_lo == NULL)
        return NULL;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL; /* alignment must be a non-zero power of two */
    if (alignment < ALLOC_ALIGN)
        alignment = ALLOC_ALIGN;
    if (size == 0)
        size = 1;
    size_t avail = (size_t)(g_hi - g_lo);
    if (alignment > avail)
        return NULL;
    size_t slack = (alignment > ALLOC_ALIGN) ? (alignment - ALLOC_ALIGN) : 0;
    if (avail - HDR_SIZE - FTR_SIZE < slack)
        return NULL;
    size_t span = ALIGN_UP(size);
    if (span < size)
        return NULL; /* size_t overflow */
    if (span > avail - HDR_SIZE - FTR_SIZE - slack)
        return NULL;
    for (fnode_t *n = g_freelist; n != NULL; n = n->next) {
        void *p = try_alloc(blk_of(n), span, alignment);
        if (p != NULL)
            return p;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_common(size, ALLOC_ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    return alloc_common(size, alignment);
}

void allocator_free(void *ptr) {
    if (ptr == NULL || g_lo == NULL)
        return;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_lo + HDR_SIZE || p >= g_hi)
        return;
    size_t off = *(const size_t *)(p - sizeof(size_t));
    if (off > (size_t)(p - g_lo) - HDR_SIZE)
        return;
    unsigned char *blk = p - off - HDR_SIZE;
    hdr_t *h = (hdr_t *)blk;
    size_t total = h->size;
    if (h->used != USED_MAGIC)
        return; /* double free or bogus pointer */
    if (total < MIN_BLOCK || total > (size_t)(g_hi - blk))
        return;

    h->used = 0;
    /* Coalesce with the next block when it is free. */
    unsigned char *nxt = blk + total;
    if (nxt < g_hi) {
        hdr_t *nh = (hdr_t *)nxt;
        if (nh->used == 0 && nh->size >= MIN_BLOCK && nh->size <= (size_t)(g_hi - nxt)) {
            fl_remove(node_of(nxt));
            total += nh->size;
        }
    }
    /* Coalesce with the previous block when it is free. */
    int merged_prev = 0;
    if (blk > g_lo) {
        hdr_t *pf = (hdr_t *)(blk - FTR_SIZE);
        if (pf->used == 0 && pf->size >= MIN_BLOCK && pf->size <= (size_t)(blk - g_lo)) {
            hdr_t *ph = (hdr_t *)(blk - pf->size);
            ph->size += total;
            total = ph->size;
            blk = (unsigned char *)ph;
            merged_prev = 1; /* its list node is already on the free list */
        }
    }
    ((hdr_t *)blk)->size = total; /* keep header in sync after any merge */
    set_ftr(blk, total, 0);
    if (!merged_prev)
        fl_push(node_of(blk));
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL)
        return allocator_malloc(new_size);
    if (g_lo == NULL)
        return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_lo + HDR_SIZE || p >= g_hi)
        return NULL;
    size_t off = *(const size_t *)(p - sizeof(size_t));
    if (off > (size_t)(p - g_lo) - HDR_SIZE)
        return NULL;
    unsigned char *blk = p - off - HDR_SIZE;
    hdr_t *h = (hdr_t *)blk;
    if (h->used != USED_MAGIC)
        return NULL;
    size_t total = h->size;
    if (total < MIN_BLOCK || total > (size_t)(g_hi - blk))
        return NULL;
    size_t cap = total - HDR_SIZE - off - FTR_SIZE;
    size_t want = ALIGN_UP(new_size);
    if (want < new_size)
        return NULL; /* size_t overflow */
    size_t target = HDR_SIZE + off + want + FTR_SIZE;
    if (target < want)
        return NULL;

    if (cap >= want) {
        /* Fits already; shrink and return the tail when worthwhile. */
        if (total - target >= MIN_BLOCK) {
            size_t rem = total - target;
            unsigned char *tb = blk + target;
            unsigned char *tend = blk + total;
            /* Coalesce the new tail with free blocks that follow. */
            while (tend < g_hi) {
                hdr_t *nh = (hdr_t *)tend;
                if (nh->used != 0 || nh->size < MIN_BLOCK || nh->size > (size_t)(g_hi - tend))
                    break;
                fl_remove(node_of(tend));
                rem += nh->size;
                tend += nh->size;
            }
            h->size = target;
            set_ftr(blk, target, USED_MAGIC);
            make_free_block(tb, rem);
            fl_push(node_of(tb));
        }
        return p;
    }

    /* Grow in place by absorbing the run of consecutive free blocks that
     * follows (the full run, so the split tail below cannot end up
     * adjacent to another free block). */
    size_t avail = total;
    unsigned char *nxt = blk + total;
    while (nxt < g_hi) {
        hdr_t *nh = (hdr_t *)nxt;
        if (nh->used != 0 || nh->size < MIN_BLOCK || nh->size > (size_t)(g_hi - nxt))
            break;
        avail += nh->size;
        nxt += nh->size;
    }
    if (avail >= target) {
        size_t merged = total;
        unsigned char *q = blk + total;
        while (q < nxt) {
            hdr_t *nh = (hdr_t *)q;
            fl_remove(node_of(q));
            merged += nh->size;
            q += nh->size;
        }
        h->size = merged;
        set_ftr(blk, merged, USED_MAGIC);
        if (merged - target >= MIN_BLOCK) {
            h->size = target;
            set_ftr(blk, target, USED_MAGIC);
            make_free_block(blk + target, merged - target);
            fl_push(node_of(blk + target));
        }
        return p;
    }

    /* Move: allocate, copy, free. Preserve over-alignment by requesting
     * the current pointer's own alignment (>= the original request). */
    size_t alignment = ALLOC_ALIGN;
    if (off != 0) {
        uintptr_t x = (uintptr_t)p;
        uintptr_t low = x & (~x + 1u); /* lowest set bit of the address */
        if (low > (uintptr_t)ALLOC_ALIGN)
            alignment = (size_t)low;
    }
    void *np = alloc_common(new_size, alignment);
    if (np == NULL && alignment != ALLOC_ALIGN)
        np = alloc_common(new_size, ALLOC_ALIGN);
    if (np == NULL)
        return NULL;
    memcpy(np, p, cap < new_size ? cap : new_size);
    allocator_free(ptr);
    return np;
}
