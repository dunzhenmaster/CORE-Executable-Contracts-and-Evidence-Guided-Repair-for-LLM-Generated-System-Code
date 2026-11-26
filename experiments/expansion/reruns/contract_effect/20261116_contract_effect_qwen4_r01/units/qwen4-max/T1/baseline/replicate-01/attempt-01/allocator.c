#include "allocator.h"

#include <stdint.h>
#include <string.h>

/* Block layout: [Header][payload...][Footer], header and footer identical.
 * meta: bit 0 = in-use flag, remaining bits = payload alignment. */
typedef struct Block {
    size_t size; /* total block bytes, including header and footer */
    size_t meta;
} Block;

#define BASE_ALIGN ((size_t)16)
#define HDR_SIZE   (sizeof(Block))
#define MIN_BLOCK  (2 * HDR_SIZE + BASE_ALIGN)

static unsigned char *pool_base;
static size_t pool_size;

static size_t round_up(size_t v, size_t a) {
    return (v + (a - 1)) & ~(a - 1);
}

static int block_used(const Block *b) {
    return (int)(b->meta & 1);
}

static size_t block_align(const Block *b) {
    return b->meta >> 1;
}

static void write_block(unsigned char *p, size_t size, int used, size_t align) {
    Block *h = (Block *)p;
    Block *f = (Block *)(p + size - HDR_SIZE);
    h->size = size;
    h->meta = (align << 1) | (used ? 1u : 0u);
    *f = *h;
}

void allocator_init(void *pool, size_t pool_bytes) {
    pool_base = NULL;
    pool_size = 0;
    if (!pool) return;

    uintptr_t raw = (uintptr_t)pool;
    uintptr_t aligned = (raw + (BASE_ALIGN - 1)) & ~(uintptr_t)(BASE_ALIGN - 1);
    size_t skip = (size_t)(aligned - raw);
    if (pool_bytes <= skip) return;

    size_t usable = (pool_bytes - skip) & ~(BASE_ALIGN - 1);
    if (usable < MIN_BLOCK) return;

    pool_base = (unsigned char *)aligned;
    pool_size = usable;
    write_block(pool_base, usable, 0, BASE_ALIGN);
}

static void *allocate(size_t size, size_t alignment) {
    if (!pool_base || size == 0) return NULL;
    if (size > pool_size || alignment > pool_size) return NULL;
    if (alignment < BASE_ALIGN) alignment = BASE_ALIGN;

    size_t payload = round_up(size, BASE_ALIGN);
    unsigned char *end = pool_base + pool_size;
    unsigned char *p = pool_base;

    while (p < end) {
        Block *h = (Block *)p;
        size_t sz = h->size;
        if (!block_used(h)) {
            uintptr_t want = (uintptr_t)(p + HDR_SIZE);
            uintptr_t pay = (want + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
            size_t gap = (size_t)(pay - want);
            while (gap != 0 && gap < MIN_BLOCK) {
                pay += alignment;
                gap = (size_t)(pay - want);
            }
            size_t total = gap + HDR_SIZE + payload + HDR_SIZE;
            if (total <= sz) {
                if (gap != 0)
                    write_block(p, gap, 0, BASE_ALIGN);
                unsigned char *blk = (unsigned char *)pay - HDR_SIZE;
                size_t rem = sz - gap - total;
                size_t bsz = total;
                if (rem >= MIN_BLOCK)
                    write_block(blk + total, rem, 0, BASE_ALIGN);
                else
                    bsz += rem;
                write_block(blk, bsz, 1, alignment);
                return blk + HDR_SIZE;
            }
        }
        p += sz;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return allocate(size, BASE_ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) return NULL;
    return allocate(size, alignment);
}

void allocator_free(void *ptr) {
    if (!ptr || !pool_base) return;
    unsigned char *p = (unsigned char *)ptr - HDR_SIZE;
    unsigned char *end = pool_base + pool_size;
    if (p < pool_base || p >= end) return;

    Block *h = (Block *)p;
    if (!block_used(h)) return;
    size_t sz = h->size;
    write_block(p, sz, 0, BASE_ALIGN);

    unsigned char *next = p + sz;
    if (next < end) {
        Block *nh = (Block *)next;
        if (!block_used(nh)) {
            sz += nh->size;
            write_block(p, sz, 0, BASE_ALIGN);
        }
    }

    if (p > pool_base) {
        Block *pf = (Block *)(p - HDR_SIZE);
        if (!block_used(pf)) {
            size_t psz = pf->size;
            write_block(p - psz, psz + sz, 0, BASE_ALIGN);
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!pool_base) return NULL;

    unsigned char *p = (unsigned char *)ptr - HDR_SIZE;
    unsigned char *end = pool_base + pool_size;
    if (p < pool_base || p >= end) return NULL;

    Block *h = (Block *)p;
    if (!block_used(h)) return NULL;
    size_t sz = h->size;
    size_t align = block_align(h);
    size_t old_payload = sz - 2 * HDR_SIZE;

    if (new_size > pool_size) return NULL;
    size_t need = round_up(new_size, BASE_ALIGN) + 2 * HDR_SIZE;

    if (need <= sz) {
        if (sz - need >= MIN_BLOCK) {
            write_block(p + need, sz - need, 0, BASE_ALIGN);
            write_block(p, need, 1, align);
        }
        return ptr;
    }

    unsigned char *next = p + sz;
    if (next < end) {
        Block *nh = (Block *)next;
        if (!block_used(nh) && sz + nh->size >= need) {
            size_t combined = sz + nh->size;
            size_t bsz = need;
            if (combined - need >= MIN_BLOCK)
                write_block(p + need, combined - need, 0, BASE_ALIGN);
            else
                bsz = combined;
            write_block(p, bsz, 1, align);
            return ptr;
        }
    }

    void *np = allocate(new_size, align);
    if (!np) return NULL;
    memcpy(np, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return np;
}