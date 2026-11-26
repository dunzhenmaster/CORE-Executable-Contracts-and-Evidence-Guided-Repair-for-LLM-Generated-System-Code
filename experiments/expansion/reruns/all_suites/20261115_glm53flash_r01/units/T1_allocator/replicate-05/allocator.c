/*
 * allocator.c — fixed-pool memory allocator.
 *
 * Layout: every block carries a 32-byte header (a multiple of the 16-byte
 * alignment) holding the payload size (kept a multiple of 16) with bit 0 as
 * the in-use flag, plus free-list links used only while the block is free.
 * Free blocks live in one doubly linked list sorted by address; allocation
 * is first fit over that list, falling back to carving from the untouched
 * "wilderness" above the high watermark g_top. Splits only leave remainders
 * that can hold a header plus 16 payload bytes. allocator_free inserts into
 * the sorted list and coalesces with exact-address neighbours. realloc
 * shrinks in place, grows by absorbing an exactly adjacent free block or
 * the wilderness, and otherwise allocates-moves-frees. aligned_alloc either
 * splits leading alignment slack into a smaller free block so the aligned
 * payload carries its own header (making free() work), or carves from the
 * wilderness leaving the slack dead — the explicit list never walks it.
 */

#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN ((size_t)16)
#define MIN_BLOCK (ALIGN)

typedef struct header {
    size_t size;          /* payload bytes, multiple of 16; bit 0 = in use */
    struct header *prev;  /* free-list links, valid only while free */
    struct header *next;
    size_t pad_;          /* keeps sizeof(header_t) a multiple of 16 */
} header_t;

_Static_assert(sizeof(header_t) % ALIGN == 0, "header size must stay 16-aligned");

#define HDR sizeof(header_t)

static unsigned char *g_base;  /* first usable pool byte (16-aligned) */
static unsigned char *g_top;   /* high watermark: [g_top, g_end) untouched */
static unsigned char *g_end;   /* one past last usable byte (16-aligned) */
static header_t *g_free;       /* free blocks, sorted by address */
static int g_ready;

static uintptr_t align_up(uintptr_t v, size_t a) {
    return (v + (a - 1)) & ~((uintptr_t)a - 1);
}

static size_t round16(size_t n) {
    return (n + (ALIGN - 1)) & ~(ALIGN - 1);
}

/* ---- address-sorted free list ------------------------------------- */

static void flist_insert(header_t *h) {
    header_t *prev = NULL;
    header_t *cur = g_free;
    while (cur && (uintptr_t)cur < (uintptr_t)h) {
        prev = cur;
        cur = cur->next;
    }
    h->prev = prev;
    h->next = cur;
    if (cur)
        cur->prev = h;
    if (prev)
        prev->next = h;
    else
        g_free = h;
}

static void flist_unlink(header_t *h) {
    if (h->prev)
        h->prev->next = h->next;
    else
        g_free = h->next;
    if (h->next)
        h->next->prev = h->prev;
    h->prev = NULL;
    h->next = NULL;
}

/* h must already be in the free list; merge the free predecessor into it.
 * Returns the surviving block. */
static header_t *coalesce_backward(header_t *h) {
    header_t *p = h->prev;
    if (p && (unsigned char *)p + HDR + p->size == (unsigned char *)h) {
        p->size += HDR + h->size;
        flist_unlink(h);
        return p;
    }
    return h;
}

/* h must already be in the free list; merge an exactly adjacent free
 * successor into it. The sorted-list invariant guarantees at most one. */
static void coalesce_forward(header_t *h) {
    header_t *n = h->next;
    if (n && (unsigned char *)n == (unsigned char *)h + HDR + h->size) {
        h->size += HDR + n->size;
        flist_unlink(n);
    }
}

/* ---- allocation helpers ------------------------------------------- */

/* Mark free block h (payload capacity cap >= need) as allocated at its own
 * 16-aligned payload, splitting a trailing remainder when worthwhile. */
static void *use_block(header_t *h, size_t need) {
    unsigned char *payload = (unsigned char *)h + HDR;
    size_t cap = h->size;
    size_t rem = cap - need;
    if (rem >= HDR + MIN_BLOCK) {
        header_t *tail = (header_t *)(payload + need);
        tail->size = rem - HDR; /* free */
        h->size = need | 1u;
        flist_insert(tail);
        coalesce_forward(tail);
    } else {
        h->size = cap | 1u; /* absorb the small remainder */
    }
    flist_unlink(h);
    return payload;
}

/* Split free block h so the aligned payload p1 carries its own header:
 * leading slack becomes a smaller free block, trailing remainder is split
 * or absorbed. Caller guarantees d = p1 - payload >= HDR + MIN_BLOCK and
 * h->size - d >= need. */
static void *use_block_aligned(header_t *h, uintptr_t p1, size_t need) {
    size_t s = h->size;
    size_t d = (size_t)(p1 - (uintptr_t)((unsigned char *)h + HDR));
    header_t *nb = (header_t *)(p1 - HDR);
    size_t rem = s - d - need;

    h->size = d - HDR; /* lead slack stays free, links untouched */
    if (rem >= HDR + MIN_BLOCK) {
        header_t *tail = (header_t *)((unsigned char *)nb + HDR + need);
        tail->size = rem - HDR;
        nb->size = need | 1u;
        flist_insert(tail);
        coalesce_forward(tail);
    } else {
        nb->size = (need + rem) | 1u;
    }
    return (void *)p1;
}

static void *find_fit(size_t need, size_t alignment) {
    for (header_t *h = g_free; h; h = h->next) {
        uintptr_t p1 = align_up((uintptr_t)h + HDR, alignment);
        size_t d = (size_t)(p1 - ((uintptr_t)h + HDR));
        if (d == 0) {
            if (h->size >= need)
                return use_block(h, need);
        } else if (d >= HDR + MIN_BLOCK && h->size >= d && h->size - d >= need) {
            return use_block_aligned(h, p1, need);
        }
    }
    return NULL;
}

/* Carve a fresh block above the high watermark. Any alignment slack below
 * the new header is dead space; the explicit free list never walks it. */
static void *carve_top(size_t need, size_t alignment) {
    uintptr_t start = (uintptr_t)g_top + HDR;
    uintptr_t p = align_up(start, alignment);
    if (p < start)
        return NULL; /* address overflow */
    if (p > (uintptr_t)g_end)
        return NULL;
    if (need > (uintptr_t)g_end - p)
        return NULL;
    header_t *h = (header_t *)(p - HDR);
    h->prev = NULL;
    h->next = NULL;
    h->size = need | 1u;
    g_top = (unsigned char *)p + need;
    return (void *)p;
}

static void *allocate(size_t size, size_t alignment) {
    size_t need = round16(size ? size : 1);
    void *p = find_fit(need, alignment);
    if (p)
        return p;
    return carve_top(need, alignment);
}

/* ---- public API ---------------------------------------------------- */

void allocator_init(void *pool, size_t pool_bytes) {
    g_ready = 0;
    g_free = NULL;
    g_base = g_top = g_end = NULL;
    if (!pool)
        return;
    uintptr_t b = align_up((uintptr_t)pool, ALIGN);
    size_t skipped = (size_t)(b - (uintptr_t)pool);
    if (skipped > pool_bytes)
        return;
    size_t usable = (pool_bytes - skipped) & ~(ALIGN - 1);
    if (usable < HDR + MIN_BLOCK)
        return;
    g_base = (unsigned char *)b;
    g_end = g_base + usable;
    g_top = g_base;
    g_ready = 1;
}

void *allocator_malloc(size_t size) {
    if (!g_ready || size > SIZE_MAX - ALIGN - HDR)
        return NULL;
    return allocate(size, ALIGN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_ready)
        return NULL;
    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (size > SIZE_MAX - ALIGN - HDR)
        return NULL;
    return allocate(size, alignment);
}

void allocator_free(void *ptr) {
    if (!ptr || !g_ready)
        return;
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_base + HDR || p > g_top)
        return; /* not one of ours */
    header_t *h = (header_t *)(p - HDR);
    if (!(h->size & 1u))
        return; /* already free: ignore double free */
    h->size &= ~(size_t)1u;
    flist_insert(h);
    h = coalesce_backward(h);
    coalesce_forward(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!g_ready)
        return NULL;
    if (!ptr)
        return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_base + HDR || p > g_top)
        return NULL;
    header_t *h = (header_t *)(p - HDR);
    if (!(h->size & 1u))
        return NULL;
    if (new_size > SIZE_MAX - ALIGN - HDR)
        return NULL;
    size_t need = round16(new_size);
    size_t old = h->size & ~(size_t)1u;

    if (need <= old) { /* shrink (or same size) in place */
        size_t rem = old - need;
        if (rem >= HDR + MIN_BLOCK) {
            header_t *tail = (header_t *)(p + need);
            tail->size = rem - HDR;
            h->size = need | 1u;
            flist_insert(tail);
            coalesce_forward(tail);
        }
        return ptr;
    }

    /* grow: absorb an exactly adjacent free successor */
    unsigned char *hend = p + old;
    header_t *n = g_free;
    while (n && (uintptr_t)n < (uintptr_t)hend)
        n = n->next;
    if (n && (unsigned char *)n == hend) {
        size_t avail = old + HDR + n->size;
        if (avail >= need) {
            flist_unlink(n);
            size_t rem = avail - need;
            if (rem >= HDR + MIN_BLOCK) {
                header_t *tail = (header_t *)(p + need);
                tail->size = rem - HDR;
                h->size = need | 1u;
                flist_insert(tail);
                coalesce_forward(tail);
            } else {
                h->size = avail | 1u;
            }
            return ptr;
        }
    }

    /* grow: extend into the wilderness when this is the newest block */
    if (hend == g_top && need - old <= (size_t)(g_end - g_top)) {
        g_top = hend + (need - old);
        h->size = need | 1u;
        return ptr;
    }

    /* fall back to allocate-move-free */
    void *moved = allocator_malloc(new_size);
    if (!moved)
        return NULL; /* original block untouched */
    memcpy(moved, ptr, old < new_size ? old : new_size);
    allocator_free(ptr);
    return moved;
}
