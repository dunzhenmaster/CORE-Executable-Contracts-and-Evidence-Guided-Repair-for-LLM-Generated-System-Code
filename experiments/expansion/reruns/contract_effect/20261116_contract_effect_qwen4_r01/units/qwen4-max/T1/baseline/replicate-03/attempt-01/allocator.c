#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_DEFAULT 16u
#define HDR_BYTES 16u
#define FOOT_BYTES 8u
#define MIN_BLOCK 32u
#define FLAG_ALLOC ((size_t)1)

static unsigned char *g_base;
static unsigned char *g_end;

static size_t round_up16(size_t n) {
    return (n + 15u) & ~(size_t)15u;
}

static size_t blk_tag(const unsigned char *b) {
    size_t v;
    memcpy(&v, b, sizeof v);
    return v;
}

static size_t blk_size(const unsigned char *b) {
    return blk_tag(b) & ~FLAG_ALLOC;
}

static int blk_used(const unsigned char *b) {
    return (blk_tag(b) & FLAG_ALLOC) != 0;
}

static void blk_write(unsigned char *b, size_t sz, int used) {
    size_t v = sz | (used ? FLAG_ALLOC : 0);
    memcpy(b, &v, sizeof v);
    memcpy(b + sz - FOOT_BYTES, &v, sizeof v);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_base = NULL;
    g_end = NULL;
    if (!pool || pool_bytes == 0) return;
    uintptr_t start = (uintptr_t)pool;
    if (pool_bytes > UINTPTR_MAX - start) return;
    uintptr_t end = start + pool_bytes;
    start = (start + 15u) & ~(uintptr_t)15u;
    end &= ~(uintptr_t)15u;
    if (end <= start || end - start < MIN_BLOCK) return;
    g_base = (unsigned char *)start;
    g_end = (unsigned char *)end;
    blk_write(g_base, (size_t)(end - start), 0);
}

/* Carve an allocation of `need` bytes out of free block [b, b+sz),
   with the payload starting `off` bytes into the block. */
static void *carve(unsigned char *b, size_t sz, size_t off, size_t need) {
    if (off > 0) blk_write(b, off, 0);
    unsigned char *nb = b + off;
    size_t rem = sz - off - need;
    if (rem >= MIN_BLOCK) {
        blk_write(nb, need, 1);
        blk_write(nb + need, rem, 0);
    } else {
        blk_write(nb, need + rem, 1);
    }
    return nb + HDR_BYTES;
}

static void *alloc_impl(size_t size, size_t alignment) {
    if (!g_base) return NULL;
    if (alignment == 0) alignment = ALIGN_DEFAULT;
    if (alignment & (alignment - 1)) return NULL;
    if (alignment < ALIGN_DEFAULT) alignment = ALIGN_DEFAULT;
    if (size > SIZE_MAX - HDR_BYTES - FOOT_BYTES - 15u) return NULL;
    size_t need = round_up16(size + HDR_BYTES + FOOT_BYTES);
    if (need < MIN_BLOCK) need = MIN_BLOCK;

    for (unsigned char *b = g_base; b + MIN_BLOCK <= g_end;) {
        size_t sz = blk_size(b);
        if (sz < MIN_BLOCK || b + sz > g_end) return NULL;
        if (!blk_used(b)) {
            size_t off = 0;
            if (alignment > ALIGN_DEFAULT) {
                uintptr_t pay = (uintptr_t)(b + HDR_BYTES);
                uintptr_t ap = (pay + alignment - 1) & ~(uintptr_t)(alignment - 1);
                if (ap < pay) return NULL;
                off = (size_t)(ap - (uintptr_t)b) - HDR_BYTES;
                if (off > 0 && off < MIN_BLOCK) {
                    b += sz;
                    continue;
                }
            }
            if (off <= sz && sz - off >= need) {
                return carve(b, sz, off, need);
            }
        }
        b += sz;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_impl(size, ALIGN_DEFAULT);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    return alloc_impl(size, alignment);
}

void allocator_free(void *ptr) {
    if (!ptr || !g_base) return;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_base + HDR_BYTES || p >= g_end) return;
    unsigned char *b = p - HDR_BYTES;
    size_t sz = blk_size(b);
    if (sz < MIN_BLOCK || b + sz > g_end || !blk_used(b)) return;

    unsigned char *n = b + sz;
    if (n + MIN_BLOCK <= g_end && !blk_used(n)) {
        size_t nsz = blk_size(n);
        if (nsz >= MIN_BLOCK && n + nsz <= g_end) sz += nsz;
    }
    if (b > g_base) {
        size_t pv;
        memcpy(&pv, b - FOOT_BYTES, sizeof pv);
        if (!(pv & FLAG_ALLOC)) {
            size_t psz = pv & ~FLAG_ALLOC;
            if (psz >= MIN_BLOCK && psz <= (size_t)(b - g_base)) {
                b -= psz;
                sz += psz;
            }
        }
    }
    blk_write(b, sz, 0);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_base) return NULL;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_base + HDR_BYTES || p >= g_end) return NULL;
    unsigned char *b = p - HDR_BYTES;
    size_t sz = blk_size(b);
    if (sz < MIN_BLOCK || b + sz > g_end || !blk_used(b)) return NULL;
    if (new_size > SIZE_MAX - HDR_BYTES - FOOT_BYTES - 15u) return NULL;
    size_t need = round_up16(new_size + HDR_BYTES + FOOT_BYTES);
    if (need < MIN_BLOCK) need = MIN_BLOCK;

    if (need <= sz) {
        if (sz - need >= MIN_BLOCK) {
            blk_write(b, need, 1);
            blk_write(b + need, sz - need, 0);
        }
        return ptr;
    }

    unsigned char *n = b + sz;
    if (n + MIN_BLOCK <= g_end && !blk_used(n)) {
        size_t nsz = blk_size(n);
        if (nsz >= MIN_BLOCK && n + nsz <= g_end && sz + nsz >= need) {
            size_t total = sz + nsz;
            size_t rem = total - need;
            if (rem >= MIN_BLOCK) {
                blk_write(b, need, 1);
                blk_write(b + need, rem, 0);
            } else {
                blk_write(b, total, 1);
            }
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    size_t cap = sz - HDR_BYTES - FOOT_BYTES;
    memcpy(np, ptr, cap < new_size ? cap : new_size);
    allocator_free(ptr);
    return np;
}