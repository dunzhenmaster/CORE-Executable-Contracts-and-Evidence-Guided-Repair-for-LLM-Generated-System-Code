/* Fixed-pool allocator: boundary-tag blocks + explicit free list.
 * All bookkeeping lives in the caller's pool and in module statics. */

#include "allocator.h"

#include <stdint.h>

#define ALIGNMENT ((size_t)16)
#define HDR_SIZE  ((size_t)16) /* sizeof(block) */
#define MIN_BLOCK ((size_t)32) /* header + room for two free-list links */

typedef struct block {
    size_t size;      /* total block bytes incl. header; bit0 = in use */
    size_t prev_size; /* total bytes of previous physical block, 0 if none */
} block;

static unsigned char *g_start; /* first header in the pool */
static size_t g_total;         /* heap bytes starting at g_start */
static block *g_free_list;     /* doubly linked list of free blocks */
static int g_ready;

static size_t blk_size(const block *b) { return b->size & ~(size_t)1; }
static int blk_used(const block *b) { return (int)(b->size & (size_t)1); }
static void blk_set(block *b, size_t sz, int used) {
    b->size = sz | (size_t)used;
}
static block *blk_next(block *b) {
    return (block *)(void *)((unsigned char *)b + blk_size(b));
}
static block *blk_prev(block *b) {
    if (b->prev_size == 0) return NULL;
    return (block *)(void *)((unsigned char *)b - b->prev_size);
}
static unsigned char *heap_end(void) { return g_start + g_total; }

/* Free-list links are stored in the payload of a free block. */
static block **fl_next(block *b) {
    return (block **)(void *)((unsigned char *)b + HDR_SIZE);
}
static block **fl_prev(block *b) {
    return (block **)(void *)((unsigned char *)b + HDR_SIZE + sizeof(block *));
}

static void fl_push(block *b) {
    *fl_prev(b) = NULL;
    *fl_next(b) = g_free_list;
    if (g_free_list) *fl_prev(g_free_list) = b;
    g_free_list = b;
}

static void fl_remove(block *b) {
    block *n = *fl_next(b);
    block *p = *fl_prev(b);
    if (p) *fl_next(p) = n;
    else g_free_list = n;
    if (n) *fl_prev(n) = p;
}

static size_t round_up(size_t v, size_t a) { return (v + (a - 1)) & ~(a - 1); }

static int ptr_in_pool(const void *p) {
    uintptr_t u, s;
    if (!g_ready || p == NULL) return 0;
    u = (uintptr_t)p;
    s = (uintptr_t)g_start;
    if (u < s + HDR_SIZE) return 0;
    if (u >= s + g_total) return 0;
    if (((u - s) & (ALIGNMENT - 1)) != 0) return 0;
    return 1;
}

static int block_valid(const block *b) {
    uintptr_t u, s;
    size_t sz;
    u = (uintptr_t)b;
    s = (uintptr_t)g_start;
    if (u < s || u >= s + g_total) return 0;
    if (((u - s) & (ALIGNMENT - 1)) != 0) return 0;
    sz = blk_size(b);
    if (sz < MIN_BLOCK || (sz & (ALIGNMENT - 1)) != 0) return 0;
    if (u + sz > s + g_total) return 0;
    if (u == s) {
        if (b->prev_size != 0) return 0;
    } else {
        if (b->prev_size < MIN_BLOCK) return 0;
        if ((b->prev_size & (ALIGNMENT - 1)) != 0) return 0;
        if (b->prev_size > u - s) return 0;
    }
    return 1;
}

/* Merge free block b with free neighbours and (re)insert it on the list.
 * b must be marked free and must not currently be on the free list. */
static void coalesce(block *b) {
    unsigned char *end = heap_end();
    block *nb;
    block *pb;
    block *after;

    nb = blk_next(b);
    if ((unsigned char *)nb < end && !blk_used(nb)) {
        fl_remove(nb);
        blk_set(b, blk_size(b) + blk_size(nb), 0);
    }

    pb = blk_prev(b);
    if (pb != NULL && !blk_used(pb)) {
        fl_remove(pb);
        blk_set(pb, blk_size(pb) + blk_size(b), 0);
        b = pb;
    }

    after = blk_next(b);
    if ((unsigned char *)after < end) after->prev_size = blk_size(b);

    fl_push(b);
}

/* Allocate a block with at least `payload` usable bytes. */
static void *alloc_block(size_t payload) {
    size_t need = payload + HDR_SIZE;
    block *fit = NULL;
    block *b;

    for (b = g_free_list; b != NULL; b = *fl_next(b)) {
        if (blk_size(b) >= need) {
            fit = b;
            break;
        }
    }
    if (fit == NULL) return NULL;

    {
        size_t total = blk_size(fit);
        fl_remove(fit);
        if (total - need >= MIN_BLOCK) {
            block *rest = (block *)(void *)((unsigned char *)fit + need);
            block *after = (block *)(void *)((unsigned char *)fit + total);
            rest->prev_size = need;
            blk_set(rest, total - need, 0);
            if ((unsigned char *)after < heap_end()) after->prev_size = total - need;
            blk_set(fit, need, 1);
            fl_push(rest);
        } else {
            blk_set(fit, total, 1);
        }
    }
    return (void *)((unsigned char *)fit + HDR_SIZE);
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t p, a;
    size_t skip, avail;
    block *b;

    g_start = NULL;
    g_total = 0;
    g_free_list = NULL;
    g_ready = 0;

    if (pool == NULL) return;
    p = (uintptr_t)pool;
    a = (p + (ALIGNMENT - 1)) & ~(uintptr_t)(ALIGNMENT - 1);
    skip = (size_t)(a - p);
    if (pool_bytes <= skip) return;
    avail = (pool_bytes - skip) & ~(ALIGNMENT - 1);
    if (avail < MIN_BLOCK) return;

    b = (block *)(void *)a;
    b->prev_size = 0;
    blk_set(b, avail, 0);
    g_start = (unsigned char *)(void *)a;
    g_total = avail;
    g_ready = 1;
    fl_push(b);
}

void *allocator_malloc(size_t size) {
    size_t payload;

    if (!g_ready) return NULL;
    if (size == 0) return NULL;
    if (size > SIZE_MAX - ALIGNMENT - HDR_SIZE) return NULL;
    payload = round_up(size, ALIGNMENT);
    if (payload < MIN_BLOCK - HDR_SIZE) payload = MIN_BLOCK - HDR_SIZE;
    return alloc_block(payload);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t payload, gap;
    uintptr_t ps, rem;
    block *b, *fit, *nblk, *after;
    size_t total, blocksz, need_block;

    if (!g_ready) return NULL;
    if (alignment == 0) return NULL;
    if ((alignment & (alignment - 1)) != 0) return NULL;
    /* Must be a multiple of sizeof(void*); for a power of two that means
       the alignment cannot be smaller than sizeof(void*). */
    if ((alignment & (sizeof(void *) - 1)) != 0) return NULL;
    if (alignment < ALIGNMENT) alignment = ALIGNMENT; /* keep block headers aligned */

    if (size > SIZE_MAX - ALIGNMENT - HDR_SIZE) return NULL;

    payload = round_up(size, ALIGNMENT);
    if (payload < MIN_BLOCK - HDR_SIZE) payload = MIN_BLOCK - HDR_SIZE;

    /* Find a free block that can hold the aligned block plus the leading
       fragment.  Do not reserve more than actually needed, otherwise a
       satisfiable request could be refused. */
    fit = NULL;
    gap = 0;
    for (b = g_free_list; b != NULL; b = *fl_next(b)) {
        size_t g;
        total = blk_size(b);
        ps = (uintptr_t)b + HDR_SIZE;
        rem = ps & ((uintptr_t)alignment - 1);
        g = rem ? (size_t)((uintptr_t)alignment - rem) : 0;
        /* A non-empty leading fragment must be a valid block by itself. */
        if (g != 0 && g < MIN_BLOCK) g += alignment;
        if (g > total - HDR_SIZE) continue;
        if (total - HDR_SIZE - g < payload) continue;
        fit = b;
        gap = g;
        break;
    }
    if (fit == NULL) return NULL;

    total = blk_size(fit);
    fl_remove(fit);
    nblk = (block *)(void *)((unsigned char *)fit + gap);
    blocksz = total - gap;
    need_block = payload + HDR_SIZE;
    after = (block *)(void *)((unsigned char *)fit + total);

    if (blocksz - need_block >= MIN_BLOCK) {
        block *tail = (block *)(void *)((unsigned char *)fit + gap + need_block);
        tail->prev_size = need_block;
        blk_set(tail, blocksz - need_block, 0);
        if ((unsigned char *)after < heap_end()) after->prev_size = blocksz - need_block;
        blk_set(nblk, need_block, 1);
        fl_push(tail);
    } else {
        blk_set(nblk, blocksz, 1);
        if ((unsigned char *)after < heap_end()) after->prev_size = blocksz;
    }

    if (gap != 0) {
        /* The physical neighbour before fit is in use (free blocks never
           touch), so the leading fragment needs no coalescing. */
        nblk->prev_size = gap;
        blk_set(fit, gap, 0);
        fl_push(fit);
    }

    return (void *)((unsigned char *)nblk + HDR_SIZE);
}

void allocator_free(void *ptr) {
    block *b;

    if (ptr == NULL) return;
    if (!ptr_in_pool(ptr)) return;
    b = (block *)(void *)((unsigned char *)ptr - HDR_SIZE);
    if (!block_valid(b)) return;
    if (!blk_used(b)) return; /* double free / not allocated */
    blk_set(b, blk_size(b), 0);
    coalesce(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block *b, *after, *nb;
    size_t cur, cur_payload, need, new_total;
    unsigned char *end;

    if (ptr == NULL) return allocator_malloc(new_size);
    if (!g_ready) return NULL;
    if (!ptr_in_pool(ptr)) return NULL;
    b = (block *)(void *)((unsigned char *)ptr - HDR_SIZE);
    if (!block_valid(b) || !blk_used(b)) return NULL;
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - ALIGNMENT - HDR_SIZE) return NULL;

    need = round_up(new_size, ALIGNMENT);
    if (need < MIN_BLOCK - HDR_SIZE) need = MIN_BLOCK - HDR_SIZE;

    cur = blk_size(b);
    cur_payload = cur - HDR_SIZE;
    end = heap_end();

    if (need <= cur_payload) {
        /* Shrink in place if the tail is a usable block. */
        if (cur - (need + HDR_SIZE) >= MIN_BLOCK) {
            block *rest;
            new_total = need + HDR_SIZE;
            rest = (block *)(void *)((unsigned char *)b + new_total);
            after = (block *)(void *)((unsigned char *)b + cur);
            rest->prev_size = new_total;
            blk_set(rest, cur - new_total, 0);
            if ((unsigned char *)after < end) after->prev_size = cur - new_total;
            blk_set(b, new_total, 1);
            coalesce(rest);
        }
        return ptr;
    }

    /* Try to grow into a free following block. */
    nb = (block *)(void *)((unsigned char *)b + cur);
    if ((unsigned char *)nb < end && !blk_used(nb)) {
        size_t combined = cur + blk_size(nb);
        if (combined - HDR_SIZE >= need) {
            fl_remove(nb);
            new_total = need + HDR_SIZE;
            if (combined - new_total >= MIN_BLOCK) {
                block *rest = (block *)(void *)((unsigned char *)b + new_total);
                after = (block *)(void *)((unsigned char *)b + combined);
                rest->prev_size = new_total;
                blk_set(rest, combined - new_total, 0);
                if ((unsigned char *)after < end) after->prev_size = combined - new_total;
                blk_set(b, new_total, 1);
                fl_push(rest);
            } else {
                after = (block *)(void *)((unsigned char *)b + combined);
                blk_set(b, combined, 1);
                if ((unsigned char *)after < end) after->prev_size = combined;
            }
            return ptr;
        }
    }

    {
        void *np = allocator_malloc(new_size);
        size_t copy, i;
        unsigned char *d, *s;
        if (np == NULL) return NULL;
        copy = cur_payload < new_size ? cur_payload : new_size;
        d = (unsigned char *)np;
        s = (unsigned char *)ptr;
        for (i = 0; i < copy; i++) d[i] = s[i];
        allocator_free(ptr);
        return np;
    }
}
