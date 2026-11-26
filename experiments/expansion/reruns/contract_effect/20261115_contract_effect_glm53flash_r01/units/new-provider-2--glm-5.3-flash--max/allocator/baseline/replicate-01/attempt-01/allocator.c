/* allocator.c
 *
 * Fixed-pool allocator behind the interface in allocator.h.
 *
 * Design: the pool is chopped into blocks, each prefixed by a small header.
 * All blocks — free and used — are linked in physical order via prev/next
 * pointers in the header, so the heap can be walked front-to-back and free
 * neighbours coalesced on free() without any external table. Requests are
 * served first-fit; oversized free blocks are split and the remainders kept
 * as free blocks. aligned_alloc() over-reserves, then carves the block so
 * its payload starts on the requested boundary, returning the front gap to
 * the pool. realloc() grows in place by swallowing free right neighbours,
 * shrinking the tail back afterwards, and only moves when that fails.
 *
 * All bookkeeping lives inside the pool plus the few statics below; no
 * system allocator, threads, signals, atomics or memory barriers are used.
 */

#include "allocator.h"

#include <stdint.h>

#define ALIGN       16u  /* payload alignment guaranteed for every block */
#define MIN_PAYLOAD 16u  /* smallest payload a split will leave behind */

typedef struct block {
    struct block *prev; /* physically previous block */
    struct block *next; /* physically next block */
    size_t size;        /* total block size in bytes, header included */
    size_t used;        /* 0 = free, 1 = in use */
} block_t;

_Static_assert(sizeof(block_t) % ALIGN == 0,
               "header size must preserve payload alignment");

static unsigned char *g_start; /* first usable, ALIGN-aligned pool byte */
static size_t g_bytes;         /* usable bytes starting at g_start */
static block_t *g_head;        /* first block in the pool */
static int g_ready;            /* set once allocator_init has succeeded */

static size_t round16(size_t n) {
    return (n + (size_t)(ALIGN - 1)) & ~(size_t)(ALIGN - 1);
}

static unsigned char *payload_of(block_t *b) {
    return (unsigned char *)b + sizeof(block_t);
}

static int in_pool(const void *p) {
    const unsigned char *c = (const unsigned char *)p;
    return g_ready != 0 && c >= g_start && c < g_start + g_bytes;
}

/* Trust a header only if it is aligned, fully inside the pool, and its size
   stays inside the pool. Bounds are checked before any field is read, so a
   bogus pointer can never make us dereference outside the pool. */
static int sane_block(const block_t *b) {
    size_t off;
    if (!in_pool(b)) return 0;
    off = (size_t)((const unsigned char *)b - g_start);
    if (off % ALIGN != 0 || off + sizeof(block_t) > g_bytes) return 0;
    if (b->size < sizeof(block_t) + MIN_PAYLOAD || b->size % ALIGN != 0) return 0;
    return off + b->size <= g_bytes && (b->used == 0 || b->used == 1);
}

/* Mark a block free and merge it with any free physical neighbours. */
static void release(block_t *b) {
    b->used = 0;
    if (b->next != NULL && b->next->used == 0) {
        block_t *n = b->next;
        b->size += n->size;
        b->next = n->next;
        if (b->next != NULL) b->next->prev = b;
    }
    if (b->prev != NULL && b->prev->used == 0) {
        block_t *p = b->prev;
        p->size += b->size;
        p->next = b->next;
        if (b->next != NULL) b->next->prev = p;
    }
}

/* Carve `total` bytes off the front of free block `b` when the remainder can
   stand alone as a block; otherwise hand out the whole block. Marks b used.
   Callers keep the invariant that no two free blocks are adjacent. */
static void carve(block_t *b, size_t total) {
    if (b->size - total >= sizeof(block_t) + MIN_PAYLOAD) {
        block_t *rest = (block_t *)((unsigned char *)b + total);
        rest->prev = b;
        rest->next = b->next;
        rest->size = b->size - total;
        rest->used = 0;
        if (rest->next != NULL) rest->next->prev = rest;
        b->next = rest;
        b->size = total;
    }
    b->used = 1;
}

/* First fit over the physical block list. Returns a used block whose payload
   can hold `want` bytes, or NULL. */
static block_t *take_block(size_t want) {
    size_t payload, total;
    block_t *b;
    if (!g_ready) return NULL;
    if (want == 0) want = 1;
    if (want > g_bytes) return NULL;
    payload = round16(want);
    if (payload < want) return NULL; /* rounded past SIZE_MAX */
    if (payload > g_bytes - sizeof(block_t)) return NULL;
    total = sizeof(block_t) + payload;
    for (b = g_head; b != NULL; b = b->next) {
        if (b->used != 0 || b->size < total) continue;
        carve(b, total);
        return b;
    }
    return NULL;
}

/* Give the tail of an oversized used block back to the pool. */
static void shrink_to(block_t *b, size_t total) {
    block_t *rest;
    if (b->size - total < sizeof(block_t) + MIN_PAYLOAD) return;
    rest = (block_t *)((unsigned char *)b + total);
    rest->prev = b;
    rest->next = b->next;
    rest->size = b->size - total;
    rest->used = 0;
    if (rest->next != NULL) rest->next->prev = rest;
    b->next = rest;
    b->size = total;
    release(rest); /* merge with a free right neighbour, if any */
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t base, start;
    size_t usable;

    g_start = NULL;
    g_bytes = 0;
    g_head = NULL;
    g_ready = 0;
    if (pool == NULL) return;

    base = (uintptr_t)pool;
    start = (base + (ALIGN - 1)) & ~(uintptr_t)(ALIGN - 1);
    if (start - base > pool_bytes) return;
    usable = pool_bytes - (size_t)(start - base);
    if (usable < sizeof(block_t) + MIN_PAYLOAD) return;
    usable &= ~(size_t)(ALIGN - 1);

    g_start = (unsigned char *)start;
    g_bytes = usable;
    g_head = (block_t *)start;
    g_head->prev = NULL;
    g_head->next = NULL;
    g_head->size = usable;
    g_head->used = 0;
    g_ready = 1;
}

void *allocator_malloc(size_t size) {
    block_t *b = take_block(size);
    return b != NULL ? payload_of(b) : NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    block_t *b;
    unsigned char *natural;
    uintptr_t q;
    size_t front;

    if (alignment == 0) alignment = 1;
    if ((alignment & (alignment - 1)) != 0) return NULL; /* not a power of two */
    if (alignment <= ALIGN) return allocator_malloc(size); /* already aligned */

    if (size == 0) size = 1;
    /* room for the payload plus worst-case alignment slack and one header */
    if (alignment > SIZE_MAX / 2 || size > SIZE_MAX - 2 * (size_t)alignment) return NULL;
    b = take_block(size + 2 * (size_t)alignment);
    if (b == NULL) return NULL;

    natural = payload_of(b);
    q = ((uintptr_t)natural + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
    if (q != (uintptr_t)natural && q - (uintptr_t)natural < sizeof(block_t)) {
        q += alignment; /* front gap too small to hold a header: skip one slot */
    }
    front = (size_t)(q - (uintptr_t)natural);
    if (front != 0) {
        /* b keeps the front gap as a free block; the aligned part becomes
           the block that backs the returned pointer */
        block_t *nb = (block_t *)(q - sizeof(block_t));
        nb->prev = b;
        nb->next = b->next;
        nb->size = b->size - front;
        nb->used = 1;
        if (nb->next != NULL) nb->next->prev = nb;
        b->next = nb;
        b->size = front;
        b->used = 0;
    }
    return (void *)q;
}

void allocator_free(void *ptr) {
    block_t *b;
    if (ptr == NULL) return;
    b = (block_t *)ptr - 1;
    if (!sane_block(b) || b->used != 1) return;
    if ((unsigned char *)ptr != payload_of(b)) return;
    release(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b, *nb;
    size_t payload, total, old_cap, keep, i;
    unsigned char *dst;
    const unsigned char *src;

    if (ptr == NULL) return allocator_malloc(new_size);

    b = (block_t *)ptr - 1;
    if (!sane_block(b) || b->used != 1) return NULL;
    if ((unsigned char *)ptr != payload_of(b)) return NULL;

    if (new_size == 0) {
        release(b);
        return NULL;
    }
    if (new_size > g_bytes) return NULL; /* can never fit, leave ptr untouched */
    payload = round16(new_size);
    if (payload < new_size) return NULL; /* overflow */
    total = sizeof(block_t) + payload;

    /* grow in place by swallowing free right neighbours */
    while (b->size < total && b->next != NULL && b->next->used == 0) {
        block_t *n = b->next;
        b->size += n->size;
        b->next = n->next;
        if (b->next != NULL) b->next->prev = b;
    }
    if (b->size >= total) {
        shrink_to(b, total);
        return (void *)ptr;
    }

    /* no room to grow here: allocate elsewhere, copy, release the old block */
    old_cap = b->size - sizeof(block_t);
    keep = old_cap < new_size ? old_cap : new_size;
    nb = take_block(new_size);
    if (nb == NULL) return NULL; /* original block left untouched */
    dst = payload_of(nb);
    src = (const unsigned char *)ptr;
    for (i = 0; i < keep; i++) dst[i] = src[i];
    release(b);
    return dst;
}
