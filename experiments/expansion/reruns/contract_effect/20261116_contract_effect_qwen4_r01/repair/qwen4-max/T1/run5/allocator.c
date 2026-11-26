#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Block layout (all sizes/offsets are multiples of 8):
 *   [0]  size_t size   : total block bytes, header + payload + footer
 *   [8]  size_t flags  : 1 = free, 0 = in use
 *   [16] size_t offset : payload offset from block start (>= HDR)
 *   ...  payload (free blocks hold the doubly-linked free list here)
 *   [size-8] size_t footer : copy of size, for backward coalescing
 */

#define HDR 24u
#define FOOT 8u
#define MIN_BLOCK (HDR + 2u * sizeof(void *) + FOOT)
#define FLAG_FREE ((size_t)1)

static unsigned char *pool_base;
static unsigned char *pool_end;
static unsigned char *free_head;

static size_t blk_size(unsigned char *b) {
    size_t s;
    memcpy(&s, b, sizeof s);
    return s;
}

static size_t blk_flags(unsigned char *b) {
    size_t f;
    memcpy(&f, b + 8, sizeof f);
    return f;
}

static size_t blk_offset(unsigned char *b) {
    size_t o;
    memcpy(&o, b + 16, sizeof o);
    return o;
}

static void set_header(unsigned char *b, size_t size, size_t flags, size_t offset) {
    memcpy(b, &size, sizeof size);
    memcpy(b + 8, &flags, sizeof flags);
    memcpy(b + 16, &offset, sizeof offset);
    memcpy(b + size - FOOT, &size, sizeof size);
}

static unsigned char *fl_prev(unsigned char *b) {
    unsigned char *p;
    memcpy(&p, b + HDR, sizeof p);
    return p;
}

static unsigned char *fl_next(unsigned char *b) {
    unsigned char *p;
    memcpy(&p, b + HDR + sizeof(void *), sizeof p);
    return p;
}

static void fl_set_prev(unsigned char *b, unsigned char *p) {
    memcpy(b + HDR, &p, sizeof p);
}

static void fl_set_next(unsigned char *b, unsigned char *p) {
    memcpy(b + HDR + sizeof(void *), &p, sizeof p);
}

static void fl_insert(unsigned char *b) {
    fl_set_prev(b, NULL);
    fl_set_next(b, free_head);
    if (free_head)
        fl_set_prev(free_head, b);
    free_head = b;
}

static void fl_remove(unsigned char *b) {
    unsigned char *p = fl_prev(b);
    unsigned char *n = fl_next(b);
    if (p)
        fl_set_next(p, n);
    else
        free_head = n;
    if (n)
        fl_set_prev(n, p);
}

static size_t round8(size_t n) {
    return (n + 7u) & ~(size_t)7u;
}

static void split_tail(unsigned char *b, size_t need) {
    size_t size = blk_size(b);
    size_t rest = size - need;
    if (rest >= MIN_BLOCK) {
        set_header(b, need, 0, blk_offset(b));
        unsigned char *r = b + need;
        /* b may be a live block (realloc shrink); its successor can already
         * be free, so coalesce the new tail to keep free blocks maximal. */
        if (b + size < pool_end) {
            unsigned char *n = b + size;
            size_t nsize = blk_size(n);
            if (blk_flags(n) == FLAG_FREE && nsize >= MIN_BLOCK &&
                b + size + nsize <= pool_end) {
                fl_remove(n);
                rest += nsize;
            }
        }
        set_header(r, rest, FLAG_FREE, HDR);
        fl_insert(r);
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    free_head = NULL;
    pool_base = NULL;
    pool_end = NULL;
    if (!pool || pool_bytes == 0)
        return;
    uintptr_t start = ((uintptr_t)pool + 7u) & ~(uintptr_t)7u;
    uintptr_t end = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)7u;
    if (end <= start || end - start < MIN_BLOCK)
        return;
    pool_base = (unsigned char *)start;
    pool_end = (unsigned char *)end;
    size_t size = (size_t)(end - start);
    set_header(pool_base, size, FLAG_FREE, HDR);
    fl_insert(pool_base);
}

void *allocator_malloc(size_t size) {
    if (size == 0 || size > SIZE_MAX - HDR - FOOT - 7u)
        return NULL;
    size_t need = HDR + round8(size) + FOOT;
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;
    for (unsigned char *b = free_head; b; b = fl_next(b)) {
        if (blk_size(b) >= need) {
            fl_remove(b);
            set_header(b, blk_size(b), 0, HDR);
            split_tail(b, need);
            return b + HDR;
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || alignment < sizeof(void *) ||
        (alignment & (alignment - 1)) != 0 ||
        size > SIZE_MAX - HDR - FOOT - 7u)
        return NULL;
    size_t rounded = round8(size);
    for (unsigned char *b = free_head; b; b = fl_next(b)) {
        size_t bsize = blk_size(b);
        uintptr_t p = ((uintptr_t)b + HDR + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
        if (p < (uintptr_t)b + HDR)
            continue;
        size_t prefix = (size_t)(p - (uintptr_t)b);
        if (prefix > bsize || rounded > bsize - prefix ||
            bsize - prefix - rounded < FOOT)
            continue;
        size_t need = prefix + rounded + FOOT;
        if (need < MIN_BLOCK)
            need = MIN_BLOCK;
        if (need > bsize)
            continue;
        /* The payload must stay at p. If the space before p - HDR can hold
         * a free block, split it off and start the allocation at p - HDR;
         * otherwise absorb the padding into the block (offset > HDR) and
         * record the offset just before the payload so free/realloc can
         * recover the block start. */
        size_t front = prefix - HDR;
        size_t offset = prefix;
        fl_remove(b);
        if (front >= MIN_BLOCK && bsize - front >= MIN_BLOCK) {
            set_header(b, front, FLAG_FREE, HDR);
            fl_insert(b);
            b = (unsigned char *)p - HDR;
            bsize -= front;
            need -= front;
            if (need < MIN_BLOCK)
                need = MIN_BLOCK;
            offset = HDR;
        }
        set_header(b, bsize, 0, offset);
        split_tail(b, need);
        if (offset != HDR)
            memcpy((unsigned char *)p - sizeof offset, &offset, sizeof offset);
        return (void *)p;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (!ptr || !pool_base)
        return;
    unsigned char *payload = (unsigned char *)ptr;
    if (payload < pool_base + HDR || payload >= pool_end)
        return;
    size_t offset = blk_offset(payload - HDR);
    if (offset < HDR || (offset & 7u) != 0 || offset > (size_t)(payload - pool_base))
        return;
    unsigned char *b = payload - offset;
    if (b < pool_base || b >= pool_end)
        return;
    size_t size = blk_size(b);
    if (size < MIN_BLOCK || (size & 7u) != 0 || b + size > pool_end ||
        blk_flags(b) == FLAG_FREE)
        return;

    if (b > pool_base) {
        size_t psize;
        memcpy(&psize, b - FOOT, sizeof psize);
        if (psize >= MIN_BLOCK && (psize & 7u) == 0 && psize <= (size_t)(b - pool_base)) {
            unsigned char *prev = b - psize;
            if (blk_flags(prev) == FLAG_FREE) {
                fl_remove(prev);
                b = prev;
                size += psize;
            }
        }
    }
    if (b + size < pool_end) {
        unsigned char *next = b + size;
        size_t nsize = blk_size(next);
        if (blk_flags(next) == FLAG_FREE && nsize >= MIN_BLOCK &&
            b + size + nsize <= pool_end) {
            fl_remove(next);
            size += nsize;
        }
    }
    set_header(b, size, FLAG_FREE, HDR);
    fl_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!pool_base || new_size > SIZE_MAX - HDR - FOOT - 7u)
        return NULL;
    unsigned char *payload = (unsigned char *)ptr;
    if (payload < pool_base + HDR || payload >= pool_end)
        return NULL;
    size_t offset = blk_offset(payload - HDR);
    if (offset < HDR || (offset & 7u) != 0 || offset > (size_t)(payload - pool_base))
        return NULL;
    unsigned char *b = payload - offset;
    size_t size = blk_size(b);
    if (b < pool_base || size < MIN_BLOCK || b + size > pool_end ||
        blk_flags(b) == FLAG_FREE)
        return NULL;
    size_t old_usable = size - offset - FOOT;
    size_t need = offset + round8(new_size) + FOOT;
    if (need < MIN_BLOCK)
        need = MIN_BLOCK;

    if (need <= size) {
        split_tail(b, need);
        return ptr;
    }

    if (b + size < pool_end) {
        unsigned char *next = b + size;
        size_t nsize = blk_size(next);
        if (blk_flags(next) == FLAG_FREE && nsize >= MIN_BLOCK &&
            size <= SIZE_MAX - nsize && size + nsize >= need &&
            b + size + nsize <= pool_end) {
            fl_remove(next);
            size_t combined = size + nsize;
            set_header(b, combined, 0, offset);
            split_tail(b, need);
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np)
        return NULL;
    memcpy(np, ptr, old_usable < new_size ? old_usable : new_size);
    allocator_free(ptr);
    return np;
}