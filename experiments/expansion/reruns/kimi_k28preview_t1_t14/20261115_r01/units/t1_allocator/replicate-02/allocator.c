#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Pool allocator: boundary-tag free list with O(1) coalescing.
 *
 * Block layout (sizes in bytes, 64-bit example):
 *
 *   [ header ][      payload       ][ footer ]
 *      8          size              8 (free blocks only)
 *
 * The pointer handed to the caller points at the payload.
 * header (size_t at payload - 8): size | IN_USE(bit0) | PREV_IN_USE(bit1)
 * footer (size_t at payload + size - 8): plain size; valid only when the
 * block is free, which is exactly when the NEXT block's PREV_IN_USE bit
 * is clear, so it is read only when valid.
 * Free-block payload starts with next/prev intrusive free-list links.
 * Payloads are aligned to 2*sizeof(size_t) = 16 bytes on 64-bit.
 */

typedef size_t hdr_t;

#define HDR_SZ      (sizeof(hdr_t))
#define ALIGN       (2 * HDR_SZ)
#define ALIGN_MASK  (ALIGN - 1)
#define MIN_PAYLOAD (4 * HDR_SZ)          /* 16 link bytes + footer */
#define IN_USE      ((hdr_t)1)
#define PREV_IN_USE ((hdr_t)2)
#define FLAG_MASK   ((hdr_t)(IN_USE | PREV_IN_USE))
#define SIZE_MASK   (~FLAG_MASK)

static unsigned char *pool_lo;   /* first payload address */
static unsigned char *pool_hi;   /* one past last payload address */
static unsigned char *free_head; /* payload ptr of first free block, or NULL */

static hdr_t  get_word(const unsigned char *p) { hdr_t v; memcpy(&v, p, HDR_SZ); return v; }
static void   put_word(unsigned char *p, hdr_t v) { memcpy(p, &v, HDR_SZ); }

static hdr_t  hdr_of(const unsigned char *b)  { return get_word(b - HDR_SZ); }
static void   set_hdr(unsigned char *b, hdr_t v) { put_word(b - HDR_SZ, v); }
static size_t blk_size(const unsigned char *b) { return hdr_of(b) & SIZE_MASK; }
static int    is_used(const unsigned char *b)  { return (hdr_of(b) & IN_USE) != 0; }
static void   set_footer(unsigned char *b) { put_word(b + blk_size(b) - HDR_SZ, blk_size(b)); }

static unsigned char *next_blk(unsigned char *b) { return b + blk_size(b) + HDR_SZ; }
static unsigned char *prev_blk(unsigned char *b)
{
    size_t prev_sz = get_word(b - 2 * HDR_SZ);   /* previous block's footer */
    return b - HDR_SZ - prev_sz;
}

static void set_flag(unsigned char *b, hdr_t flag, int on)
{
    hdr_t h = hdr_of(b);
    h = on ? (h | flag) : (h & ~flag);
    set_hdr(b, h);
}

/* ---- intrusive doubly-linked free list (LIFO) ---- */

static unsigned char *fl_next(const unsigned char *b)
{ unsigned char *p; memcpy(&p, b, sizeof(p)); return p; }
static unsigned char *fl_prev(const unsigned char *b)
{ unsigned char *p; memcpy(&p, b + sizeof(p), sizeof(p)); return p; }
static void fl_set_next(unsigned char *b, unsigned char *v) { memcpy(b, &v, sizeof(v)); }
static void fl_set_prev(unsigned char *b, unsigned char *v) { memcpy(b + sizeof(v), &v, sizeof(v)); }

static void fl_insert(unsigned char *b)
{
    fl_set_next(b, free_head);
    fl_set_prev(b, NULL);
    if (free_head) fl_set_prev(free_head, b);
    free_head = b;
}

static void fl_remove(unsigned char *b)
{
    unsigned char *n = fl_next(b);
    unsigned char *p = fl_prev(b);
    if (n) fl_set_prev(n, p);
    if (p) fl_set_next(p, n);
    else   free_head = n;
}

/* ---- block splitting / coalescing ---- */

/* Split free block b so it becomes an in-use block of `want` bytes
 * (whole block if remainder too small). Returns the payload ptr. */
static unsigned char *split_and_take(unsigned char *b, size_t want)
{
    size_t sz = blk_size(b);
    hdr_t  keep_prev = hdr_of(b) & PREV_IN_USE;
    fl_remove(b);
    if (sz >= want + HDR_SZ + MIN_PAYLOAD) {
        set_hdr(b, want | IN_USE | keep_prev);
        unsigned char *t = next_blk(b);
        set_hdr(t, (sz - want - HDR_SZ));   /* free, PREV_IN_USE = 0 */
        set_footer(t);
        set_flag(next_blk(t), PREV_IN_USE, 0);
        fl_insert(t);
    } else {
        set_hdr(b, sz | IN_USE | keep_prev);
        if (next_blk(b) < pool_hi) set_flag(next_blk(b), PREV_IN_USE, 1);
    }
    return b;
}

static unsigned char *coalesce(unsigned char *b)
{
    /* backward */
    if (!(hdr_of(b) & PREV_IN_USE)) {
        unsigned char *p = prev_blk(b);
        size_t merged = blk_size(p) + HDR_SZ + blk_size(b);
        fl_remove(p);
        set_hdr(p, merged | (hdr_of(p) & PREV_IN_USE));
        b = p;
    }
    /* forward */
    unsigned char *n = next_blk(b);
    if (n < pool_hi && !is_used(n)) {
        size_t merged = blk_size(b) + HDR_SZ + blk_size(n);
        fl_remove(n);
        set_hdr(b, merged | (hdr_of(b) & PREV_IN_USE));
    }
    set_footer(b);
    return b;
}

/* ---- core allocation over free list ---- */

static void *alloc_from(size_t payload, size_t align)
{
    size_t want = (payload + ALIGN_MASK) & ~ALIGN_MASK;
    if (want < MIN_PAYLOAD) want = MIN_PAYLOAD;

    for (unsigned char *b = free_head; b; b = fl_next(b)) {
        size_t sz = blk_size(b);
        if (sz < want) continue;

        if (align <= ALIGN) {
            return split_and_take(b, want);
        }

        /* aligned path: find aligned payload inside this block */
        size_t start = (size_t)(b - pool_lo);
        size_t off = (align - (start & (align - 1))) & (align - 1);
        if (off == 0) {
            return split_and_take(b, want);
        }
        /* off bytes of payload must be sacrificed for a header */
        if (sz < off + want) continue;

        hdr_t keep_prev = hdr_of(b) & PREV_IN_USE;
        unsigned char *a = b + off;             /* aligned payload */
        fl_remove(b);
        if (off >= HDR_SZ + MIN_PAYLOAD) {
            /* free leading fragment */
            set_hdr(b, (off - HDR_SZ) | keep_prev);   /* free */
            set_footer(b);
            fl_insert(b);
            set_hdr(a, want | IN_USE | PREV_IN_USE);
            unsigned char *t = a + want;
            size_t remain = sz - off - want;
            if (remain >= HDR_SZ + MIN_PAYLOAD) {
                set_hdr(t, remain - HDR_SZ);          /* free */
                set_footer(t);
                set_flag(next_blk(t), PREV_IN_USE, 0);
                fl_insert(t);
            } else {
                set_hdr(a, (want + remain) | IN_USE | PREV_IN_USE);
                if (next_blk(a) < pool_hi) set_flag(next_blk(a), PREV_IN_USE, 1);
            }
        } else {
            /* leading fragment too small to split off: allocate the
               whole span from b, keeping the aligned ptr inside it. */
            (void)a;
            set_hdr(b, sz | IN_USE | keep_prev);
            if (next_blk(b) < pool_hi) set_flag(next_blk(b), PREV_IN_USE, 1);
            return b;
        }
        return a;
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    pool_lo = NULL;
    pool_hi = NULL;
    free_head = NULL;
    if (!pool || pool_bytes < 2 * (HDR_SZ + MIN_PAYLOAD)) return;

    unsigned char *base = (unsigned char *)pool;
    /* align the PAYLOAD start (base + header) up to ALIGN */
    size_t lead = (ALIGN - (((size_t)(uintptr_t)base + HDR_SZ) & ALIGN_MASK)) & ALIGN_MASK;
    base += lead;
    pool_bytes -= lead;
    if (pool_bytes < HDR_SZ + MIN_PAYLOAD) return;
    pool_lo = base + HDR_SZ;
    size_t avail = (pool_bytes - HDR_SZ) & ~ALIGN_MASK;
    pool_hi = pool_lo + avail;

    set_hdr(pool_lo, avail | PREV_IN_USE);  /* one free block */
    set_footer(pool_lo);
    fl_insert(pool_lo);
}

void *allocator_malloc(size_t size)
{
    if (size == 0) size = 1;
    return alloc_from(size, ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment < sizeof(void *)) return NULL;
    if ((alignment & (alignment - 1)) != 0) return NULL;   /* not power of 2 */
    if (size == 0) size = 1;
    return alloc_from(size, alignment);
}

void allocator_free(void *ptr)
{
    if (!ptr) return;
    unsigned char *b = (unsigned char *)ptr;
    set_flag(b, IN_USE, 0);
    fl_insert(coalesce(b));
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) { allocator_free(ptr); return NULL; }

    unsigned char *b = (unsigned char *)ptr;
    size_t old = blk_size(b);
    size_t want = (new_size + ALIGN_MASK) & ~ALIGN_MASK;
    if (want < MIN_PAYLOAD) want = MIN_PAYLOAD;

    if (want <= old) {
        if (old >= want + HDR_SZ + MIN_PAYLOAD) {
            hdr_t keep_prev = hdr_of(b) & PREV_IN_USE;
            set_hdr(b, want | IN_USE | keep_prev);
            unsigned char *t = next_blk(b);
            set_hdr(t, (old - want - HDR_SZ));  /* free, PREV_IN_USE = 0 */
            set_flag(next_blk(t), PREV_IN_USE, 0);
            fl_insert(coalesce(t));
        }
        return ptr;
    }

    /* grow into the next block when possible */
    unsigned char *n = next_blk(b);
    if (n < pool_hi && !is_used(n) && old + HDR_SZ + blk_size(n) >= want) {
        size_t total = old + HDR_SZ + blk_size(n);
        fl_remove(n);
        hdr_t keep_prev = hdr_of(b) & PREV_IN_USE;
        if (total >= want + HDR_SZ + MIN_PAYLOAD) {
            set_hdr(b, want | IN_USE | keep_prev);
            unsigned char *t = next_blk(b);
            set_hdr(t, (total - want - HDR_SZ));  /* free */
            set_footer(t);
            set_flag(next_blk(t), PREV_IN_USE, 0);
            fl_insert(t);
        } else {
            set_hdr(b, total | IN_USE | keep_prev);
            if (next_blk(b) < pool_hi) set_flag(next_blk(b), PREV_IN_USE, 1);
        }
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, old < new_size ? old : new_size);
    allocator_free(ptr);
    return np;
}
