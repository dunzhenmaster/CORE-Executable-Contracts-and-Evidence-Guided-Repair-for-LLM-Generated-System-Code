#include "allocator.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into a sequence of contiguous chunks.  Every chunk owns a
 * 32 byte header placed at its very beginning; the chunk payload follows it.
 *
 *   [ total | prev | data | flags | pad ]  payload
 *    0       8     16     24      28
 *
 *   total  - bytes owned by the chunk, header included
 *   prev   - bytes owned by the physically previous chunk (0 for the first)
 *   data   - usable bytes available to the caller (0 for free chunks)
 *   flags  - bit 0: chunk is free
 *   pad    - bytes between the header and the user visible pointer
 *
 * The user visible pointer of a chunk is  chunk + HDR_SIZE + pad, so the pad
 * field is what makes over-aligned allocations possible.  Headers live inside
 * the pool, therefore no system allocator is ever used.
 */

#define HDR_SIZE ((size_t)32)
#define OFF_TOTAL ((size_t)0)
#define OFF_PREV ((size_t)8)
#define OFF_DATA ((size_t)16)
#define OFF_FLAGS ((size_t)24)
#define OFF_PAD ((size_t)28)
#define FLAG_FREE ((uint32_t)1)

static unsigned char *g_pool;
static unsigned char *g_pool_end;
static int g_ready;

static uint64_t rd64(const unsigned char *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void wr64(unsigned char *p, uint64_t v)
{
    memcpy(p, &v, sizeof v);
}

static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void wr32(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, sizeof v);
}

static size_t c_total(const unsigned char *c)
{
    return (size_t)rd64(c + OFF_TOTAL);
}

static size_t c_prev(const unsigned char *c)
{
    return (size_t)rd64(c + OFF_PREV);
}

static size_t c_data(const unsigned char *c)
{
    return (size_t)rd64(c + OFF_DATA);
}

static int c_is_free(const unsigned char *c)
{
    return (rd32(c + OFF_FLAGS) & FLAG_FREE) != 0;
}

static size_t c_pad(const unsigned char *c)
{
    return (size_t)rd32(c + OFF_PAD);
}

static void set_chunk(unsigned char *c, size_t total, size_t prev, size_t data,
                      uint32_t flags, size_t pad)
{
    wr64(c + OFF_TOTAL, (uint64_t)total);
    wr64(c + OFF_PREV, (uint64_t)prev);
    wr64(c + OFF_DATA, (uint64_t)data);
    wr32(c + OFF_FLAGS, flags);
    wr32(c + OFF_PAD, (uint32_t)pad);
}

/* padding needed so that chunk_start + HDR_SIZE + pad is a multiple of align */
static size_t pad_for(const unsigned char *c, size_t align)
{
    uintptr_t addr = (uintptr_t)c + HDR_SIZE;
    return (size_t)((align - (addr % align)) % align);
}

static int is_pow2(size_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

/*
 * Carve an allocation out of a free chunk, keeping the alignment slack inside
 * the allocated chunk (a small amount of space is wasted until the chunk is
 * released).
 */
static int carve_a(unsigned char *c, size_t align, size_t size, void **out)
{
    size_t total = c_total(c);
    size_t pad = pad_for(c, align);
    size_t need;

    if (pad > 0xFFFFFFFFu) {
        return 0;
    }
    if (size > SIZE_MAX - HDR_SIZE - pad) {
        return 0;
    }
    need = HDR_SIZE + pad + size;
    if (need > total) {
        return 0;
    }

    size_t rem = total - need;
    if (rem != 0 && rem < HDR_SIZE) {
        /* not enough room for another header: keep the whole chunk */
        set_chunk(c, total, c_prev(c), total - HDR_SIZE - pad, 0, pad);
        *out = c + HDR_SIZE + pad;
        return 1;
    }
    if (rem >= HDR_SIZE) {
        unsigned char *tail = c + need;
        unsigned char *after = tail + rem;
        set_chunk(tail, rem, need, 0, FLAG_FREE, 0);
        if (after < g_pool_end) {
            wr64(after + OFF_PREV, (uint64_t)rem);
        }
    }
    set_chunk(c, need, c_prev(c), size, 0, pad);
    *out = c + HDR_SIZE + pad;
    return 1;
}

/*
 * Carve an allocation out of a free chunk by splitting off a free prefix
 * chunk.  No space is lost to alignment: the prefix stays reclaimable.
 */
static int carve_b(unsigned char *c, size_t align, size_t size, void **out)
{
    size_t total = c_total(c);
    size_t prev = c_prev(c);
    size_t p0 = pad_for(c, align);
    size_t d;
    size_t need;
    size_t rem;
    size_t alloc_total;

    if (p0 == 0) {
        d = 0;
    } else if (p0 >= HDR_SIZE) {
        d = p0;
    } else {
        size_t steps = (HDR_SIZE - p0 + align - 1) / align;
        if (steps > (SIZE_MAX - p0) / align) {
            return 0;
        }
        d = p0 + steps * align;
    }
    if (d > total) {
        return 0;
    }
    if (size > SIZE_MAX - d - HDR_SIZE) {
        return 0;
    }
    need = d + HDR_SIZE + size;
    if (need > total) {
        return 0;
    }

    rem = total - need;
    alloc_total = HDR_SIZE + size;
    if (rem != 0 && rem < HDR_SIZE) {
        alloc_total = total - d;
        rem = 0;
    }

    unsigned char *a = c + d;
    if (d > 0) {
        set_chunk(c, d, prev, 0, FLAG_FREE, 0);
    }
    set_chunk(a, alloc_total, d > 0 ? d : prev, size, 0, 0);
    if (rem >= HDR_SIZE) {
        unsigned char *tail = a + alloc_total;
        unsigned char *after = tail + rem;
        set_chunk(tail, rem, alloc_total, 0, FLAG_FREE, 0);
        if (after < g_pool_end) {
            wr64(after + OFF_PREV, (uint64_t)rem);
        }
    } else {
        /* the allocation swallowed the remainder: the chunk that follows is
           now adjacent to the allocated chunk, not to the original one */
        unsigned char *after = a + alloc_total;
        if (after < g_pool_end) {
            wr64(after + OFF_PREV, (uint64_t)alloc_total);
        }
    }
    *out = a + HDR_SIZE;
    return 1;
}

static void *alloc_impl(size_t align, size_t size)
{
    unsigned char *c;

    if (!g_ready || size == 0) {
        return NULL;
    }
    if (!is_pow2(align) || align % sizeof(void *) != 0) {
        return NULL;
    }
    if (size > SIZE_MAX - HDR_SIZE - align) {
        return NULL;
    }

    for (c = g_pool; c < g_pool_end;) {
        size_t t = c_total(c);
        if (t < HDR_SIZE) {
            break;
        }
        if (c_is_free(c)) {
            void *out = NULL;
            size_t pad = pad_for(c, align);
            int ok = (pad < HDR_SIZE) ? carve_a(c, align, size, &out)
                                      : carve_b(c, align, size, &out);
            if (ok) {
                return out;
            }
        }
        c += t;
    }

    for (c = g_pool; c < g_pool_end;) {
        size_t t = c_total(c);
        if (t < HDR_SIZE) {
            break;
        }
        if (c_is_free(c)) {
            void *out = NULL;
            size_t pad = pad_for(c, align);
            int ok = (pad < HDR_SIZE) ? carve_b(c, align, size, &out)
                                      : carve_a(c, align, size, &out);
            if (ok) {
                return out;
            }
        }
        c += t;
    }

    return NULL;
}

static unsigned char *find_chunk(void *ptr)
{
    unsigned char *c;
    unsigned char *target = (unsigned char *)ptr;

    for (c = g_pool; c && c < g_pool_end;) {
        size_t t = c_total(c);
        if (t < HDR_SIZE) {
            break;
        }
        if (!c_is_free(c) && c + HDR_SIZE + c_pad(c) == target) {
            return c;
        }
        c += t;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_pool = (unsigned char *)pool;
    g_pool_end = NULL;
    g_ready = 0;

    if (!pool || pool_bytes < HDR_SIZE) {
        g_pool = NULL;
        return;
    }
    g_pool_end = g_pool + pool_bytes;
    set_chunk(g_pool, pool_bytes, 0, 0, FLAG_FREE, 0);
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    return alloc_impl(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!is_pow2(alignment) || alignment % sizeof(void *) != 0) {
        return NULL;
    }
    return alloc_impl(alignment, size);
}

void allocator_free(void *ptr)
{
    unsigned char *c;

    if (!g_ready || !ptr) {
        return;
    }
    c = find_chunk(ptr);
    if (!c) {
        return;
    }

    set_chunk(c, c_total(c), c_prev(c), 0, FLAG_FREE, 0);

    /* merge with the following free chunk */
    {
        unsigned char *next = c + c_total(c);
        if (next < g_pool_end && c_is_free(next)) {
            set_chunk(c, c_total(c) + c_total(next), c_prev(c), 0, FLAG_FREE, 0);
        }
    }

    /* merge with the preceding free chunk */
    {
        size_t pv = c_prev(c);
        if (pv != 0) {
            unsigned char *p = c - pv;
            if (p >= g_pool && p < c && c_is_free(p)) {
                set_chunk(p, c_total(p) + c_total(c), c_prev(p), 0, FLAG_FREE, 0);
                c = p;
            }
        }
    }

    {
        unsigned char *after = c + c_total(c);
        if (after < g_pool_end) {
            wr64(after + OFF_PREV, (uint64_t)c_total(c));
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *c;
    size_t old_data;
    size_t pad;
    size_t total;

    if (!g_ready) {
        return NULL;
    }
    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    c = find_chunk(ptr);
    if (!c) {
        return NULL;
    }
    old_data = c_data(c);
    pad = c_pad(c);
    total = c_total(c);

    if (new_size <= old_data) {
        /* shrink in place, release the tail */
        size_t need = HDR_SIZE + pad + new_size;
        size_t rem = total - need;
        if (rem >= HDR_SIZE) {
            unsigned char *tail = c + need;
            unsigned char *after = tail + rem;
            /* do not leave two adjacent free chunks behind */
            if (after < g_pool_end && c_is_free(after)) {
                rem += c_total(after);
                after = tail + rem;
            }
            set_chunk(tail, rem, need, 0, FLAG_FREE, 0);
            if (after < g_pool_end) {
                wr64(after + OFF_PREV, (uint64_t)rem);
            }
            set_chunk(c, need, c_prev(c), new_size, 0, pad);
        } else {
            set_chunk(c, total, c_prev(c), new_size, 0, pad);
        }
        return ptr;
    }

    /* grow: try to take over the following free chunk */
    if (new_size > SIZE_MAX - HDR_SIZE - pad) {
        return NULL;
    }
    {
        size_t need = HDR_SIZE + pad + new_size;
        unsigned char *next = c + total;
        if (need > total && next < g_pool_end && c_is_free(next)) {
            size_t nt = c_total(next);
            size_t deficit = need - total;
            if (nt >= deficit) {
                size_t rem = nt - deficit;
                size_t take = deficit;
                size_t newtotal;
                if (rem != 0 && rem < HDR_SIZE) {
                    take = nt;
                    rem = 0;
                }
                newtotal = total + take;
                if (rem >= HDR_SIZE) {
                    unsigned char *tail = next + take;
                    unsigned char *after = tail + rem;
                    set_chunk(tail, rem, newtotal, 0, FLAG_FREE, 0);
                    if (after < g_pool_end) {
                        wr64(after + OFF_PREV, (uint64_t)rem);
                    }
                }
                set_chunk(c, newtotal, c_prev(c), newtotal - HDR_SIZE - pad, 0, pad);
                {
                    unsigned char *after2 = c + newtotal;
                    if (after2 < g_pool_end) {
                        wr64(after2 + OFF_PREV, (uint64_t)newtotal);
                    }
                }
                return ptr;
            }
        }
    }

    /* fall back to a fresh block */
    {
        void *np = alloc_impl(sizeof(void *), new_size);
        if (!np) {
            return NULL;
        }
        memcpy(np, ptr, old_data < new_size ? old_data : new_size);
        allocator_free(ptr);
        return np;
    }
}
