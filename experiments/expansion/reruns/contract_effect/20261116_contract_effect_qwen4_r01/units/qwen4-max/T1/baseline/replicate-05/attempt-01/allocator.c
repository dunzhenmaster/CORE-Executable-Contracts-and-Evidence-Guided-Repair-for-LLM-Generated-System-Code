#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN 16u
#define HDR 16u   /* size_flags + payload_off */
#define FTR 8u    /* footer repeats size_flags */
#define MINB 48u  /* header + two free-list links + footer, rounded to 16 */
#define USED ((size_t)1)
#define SIZE_MASK (~(size_t)15)

typedef struct Block {
    size_t size_flags;
    size_t payload_off;
} Block;

static unsigned char *pool_start;
static unsigned char *pool_end;
static size_t pool_total;
static Block *free_head;

static size_t align_up(size_t v, size_t a) {
    return (v + a - 1) & ~(a - 1);
}

static Block **fl_next(Block *b) { return (Block **)((unsigned char *)b + HDR); }
static Block **fl_prev(Block *b) { return (Block **)((unsigned char *)b + HDR + 8); }

static void write_footer(Block *b) {
    size_t sz = b->size_flags & SIZE_MASK;
    *(size_t *)((unsigned char *)b + sz - FTR) = b->size_flags;
}

static void mark(Block *b, size_t sz, int used) {
    b->size_flags = sz | (used ? USED : 0);
    write_footer(b);
}

static void fl_insert(Block *b) {
    *fl_next(b) = free_head;
    *fl_prev(b) = NULL;
    if (free_head) *fl_prev(free_head) = b;
    free_head = b;
}

static void fl_remove(Block *b) {
    Block *n = *fl_next(b);
    Block *p = *fl_prev(b);
    if (p) *fl_next(p) = n;
    else free_head = n;
    if (n) *fl_prev(n) = p;
}

static int is_free(Block *b) { return (b->size_flags & USED) == 0; }

/* Carve a free remainder off the tail of b if it is big enough. */
static void split_tail(Block *b, size_t keep) {
    size_t total = b->size_flags & SIZE_MASK;
    if (total - keep >= MINB) {
        Block *r = (Block *)((unsigned char *)b + keep);
        mark(r, total - keep, 0);
        fl_insert(r);
        mark(b, keep, 1);
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t s = align_up((uintptr_t)pool, ALIGN);
    size_t skip = (size_t)(s - (uintptr_t)pool);
    free_head = NULL;
    if (skip >= pool_bytes) {
        pool_start = pool_end = NULL;
        pool_total = 0;
        return;
    }
    size_t bytes = (pool_bytes - skip) & SIZE_MASK;
    if (bytes < MINB) {
        pool_start = pool_end = NULL;
        pool_total = 0;
        return;
    }
    pool_start = (unsigned char *)s;
    pool_end = pool_start + bytes;
    pool_total = bytes;
    Block *b = (Block *)pool_start;
    b->payload_off = HDR;
    mark(b, bytes, 0);
    fl_insert(b);
}

void *allocator_malloc(size_t size) {
    if (!pool_start || size > pool_total - HDR - FTR) return NULL;
    size_t need = align_up(HDR + size + FTR, ALIGN);
    if (need < MINB) need = MINB;
    for (Block *b = free_head; b; b = *fl_next(b)) {
        size_t sz = b->size_flags & SIZE_MASK;
        if (sz >= need) {
            fl_remove(b);
            mark(b, sz, 1);
            split_tail(b, need);
            b->payload_off = HDR;
            return (unsigned char *)b + HDR;
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!pool_start || alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment < 8) alignment = 8;
    if (size > pool_total || alignment > pool_total) return NULL;
    size_t need = align_up(HDR + 8 + size + FTR + alignment, ALIGN);
    if (need < size) return NULL; /* overflow */
    for (Block *b = free_head; b; b = *fl_next(b)) {
        size_t sz = b->size_flags & SIZE_MASK;
        if (sz >= need) {
            fl_remove(b);
            uintptr_t pay = ((uintptr_t)b + HDR + 8 + alignment - 1) & ~(uintptr_t)(alignment - 1);
            size_t off = (size_t)(pay - (uintptr_t)b);
            size_t keep = align_up(off + size + FTR, ALIGN);
            mark(b, sz, 1);
            split_tail(b, keep);
            b->payload_off = off;
            *(size_t *)(pay - 8) = off;
            return (void *)pay;
        }
    }
    return NULL;
}

static Block *block_of(void *ptr) {
    size_t off = *(size_t *)((unsigned char *)ptr - 8);
    return (Block *)((unsigned char *)ptr - off);
}

void allocator_free(void *ptr) {
    if (!ptr || !pool_start) return;
    Block *b = block_of(ptr);
    if (is_free(b)) return;
    size_t sz = b->size_flags & SIZE_MASK;

    unsigned char *nb = (unsigned char *)b + sz;
    if (nb < pool_end) {
        Block *n = (Block *)nb;
        if (is_free(n)) {
            fl_remove(n);
            sz += n->size_flags & SIZE_MASK;
        }
    }
    if ((unsigned char *)b > pool_start) {
        size_t psf = *(size_t *)((unsigned char *)b - FTR);
        if ((psf & USED) == 0) {
            Block *p = (Block *)((unsigned char *)b - (psf & SIZE_MASK));
            fl_remove(p);
            sz += p->size_flags & SIZE_MASK;
            b = p;
        }
    }
    mark(b, sz, 0);
    fl_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    Block *b = block_of(ptr);
    size_t total = b->size_flags & SIZE_MASK;
    size_t off = b->payload_off;
    size_t usable = total - off - FTR;
    if (new_size <= usable) return ptr;

    unsigned char *nb = (unsigned char *)b + total;
    if (nb < pool_end) {
        Block *n = (Block *)nb;
        if (is_free(n)) {
            size_t merged = total + (n->size_flags & SIZE_MASK);
            if (merged - off - FTR >= new_size) {
                fl_remove(n);
                size_t keep = align_up(off + new_size + FTR, ALIGN);
                if (keep < MINB) keep = MINB;
                mark(b, merged, 1);
                split_tail(b, keep);
                return ptr;
            }
        }
    }
    void *p = allocator_malloc(new_size);
    if (!p) return NULL;
    memcpy(p, ptr, usable < new_size ? usable : new_size);
    allocator_free(ptr);
    return p;
}