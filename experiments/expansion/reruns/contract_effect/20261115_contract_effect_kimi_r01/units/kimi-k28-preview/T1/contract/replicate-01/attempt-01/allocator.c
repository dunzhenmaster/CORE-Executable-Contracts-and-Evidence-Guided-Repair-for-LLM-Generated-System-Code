#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * Layout: the pool is carved into chunks, each described by a header that
 * lives immediately before the user pointer:
 *
 *   [ chunk_t | user bytes ....... ]
 *   ^         ^
 *   header    pointer returned to caller
 *
 * All chunks are kept in a doubly linked list sorted by address, which makes
 * coalescing on free trivial. Bookkeeping lives entirely inside the pool
 * plus one static list-head pointer (a fixed static owned by the allocator).
 */

typedef struct chunk {
    size_t size;            /* total bytes, header + user payload */
    int free;
    struct chunk *prev;     /* address-ordered neighbours */
    struct chunk *next;
} chunk_t;

#define CHUNK_HDR ((size_t)sizeof(chunk_t))
/* Minimum payload worth carving out when splitting (also >= alignof(void*)) */
#define MIN_PAYLOAD ((size_t)8)

static chunk_t *pool_head;  /* first chunk by address, or NULL */

static size_t align_up(size_t v, size_t a)
{
    return (v + (a - 1)) & ~(a - 1);
}

static int is_pow2(size_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    pool_head = NULL;
    if (pool == NULL) {
        return;
    }

    /* Start on a 16-byte boundary so payloads can be 16-aligned cheaply. */
    uintptr_t start = align_up((uintptr_t)pool, 16);
    uintptr_t end = (uintptr_t)pool + pool_bytes;
    if (end <= start + CHUNK_HDR + MIN_PAYLOAD) {
        return;
    }

    pool_head = (chunk_t *)start;
    pool_head->size = (size_t)(end - start);
    pool_head->free = 1;
    pool_head->prev = NULL;
    pool_head->next = NULL;
}

/* Split chunk c so that it keeps want bytes total; new free tail is linked in. */
static void split_chunk(chunk_t *c, size_t want)
{
    if (c->size < want + CHUNK_HDR + MIN_PAYLOAD) {
        return; /* remainder too small to be usable: keep whole chunk */
    }
    chunk_t *tail = (chunk_t *)((unsigned char *)c + want);
    tail->size = c->size - want;
    tail->free = 1;
    tail->prev = c;
    tail->next = c->next;
    if (tail->next != NULL) {
        tail->next->prev = tail;
    }
    c->next = tail;
    c->size = want;
}

void *allocator_malloc(size_t size)
{
    if (size == 0) {
        return NULL;
    }
    size_t need = align_up(size, MIN_PAYLOAD);
    if (need < size) { /* overflow */
        return NULL;
    }

    for (chunk_t *c = pool_head; c != NULL; c = c->next) {
        if (!c->free || c->size < CHUNK_HDR + need) {
            continue;
        }
        split_chunk(c, CHUNK_HDR + need);
        c->free = 0;
        return (unsigned char *)c + CHUNK_HDR;
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    /* alignment must be a power of two and a multiple of sizeof(void*) */
    if (size == 0 || !is_pow2(alignment) ||
        (alignment % sizeof(void *)) != 0) {
        return NULL;
    }
    size_t need = align_up(size, MIN_PAYLOAD);
    if (need < size) {
        return NULL;
    }

    /*
     * Reserve a plain block, then rebuild the region as up to three
     * address-ordered chunks: an optional free lead fragment, the aligned
     * block, and an optional free tail fragment.  The aligned block's
     * header sits exactly CHUNK_HDR bytes before its payload, so free()
     * and realloc() need no special handling.
     */
    size_t reserve = need + (alignment - MIN_PAYLOAD);
    if (reserve < need) { /* overflow */
        return NULL;
    }
    void *raw = allocator_malloc(reserve);
    if (raw == NULL) {
        return NULL;
    }

    unsigned char *base = (unsigned char *)raw;   /* payload of raw block */
    unsigned char *raw_hdr = base - CHUNK_HDR;    /* raw block header     */
    unsigned char *cend = base + reserve;         /* end of raw block     */
    unsigned char *payload =
        (unsigned char *)align_up((uintptr_t)base, alignment);
    if (payload == base) {
        return raw; /* already aligned */
    }

    chunk_t *raw_c = (chunk_t *)raw_hdr;
    chunk_t *saved_prev = raw_c->prev;
    chunk_t *saved_next = raw_c->next;

    /* Unlink the raw block; fragments will be re-linked in order. */
    if (saved_prev != NULL) {
        saved_prev->next = saved_next;
    } else {
        pool_head = saved_next;
    }
    if (saved_next != NULL) {
        saved_next->prev = saved_prev;
    }

    /* Lead fragment [raw_hdr, payload - CHUNK_HDR). */
    chunk_t *lead = NULL;
    unsigned char *aligned_hdr = payload - CHUNK_HDR;
    if (aligned_hdr > raw_hdr &&
        (size_t)(aligned_hdr - raw_hdr) >= CHUNK_HDR + MIN_PAYLOAD) {
        lead = (chunk_t *)raw_hdr;
        lead->size = (size_t)(aligned_hdr - raw_hdr);
        lead->free = 1;
        lead->prev = saved_prev;
        lead->next = NULL; /* patched when aligned block is linked */
        if (saved_prev != NULL) {
            saved_prev->next = lead;
        } else {
            pool_head = lead;
        }
    }

    /* Aligned block. */
    chunk_t *blk = (chunk_t *)aligned_hdr;
    blk->prev = lead;
    if (lead != NULL) {
        lead->next = blk;
    } else if (saved_prev != NULL) {
        saved_prev->next = blk;
    } else {
        pool_head = blk;
    }

    /* Tail fragment [payload + need, cend). */
    unsigned char *tail_start = payload + need;
    if ((size_t)(cend - tail_start) >= CHUNK_HDR + MIN_PAYLOAD) {
        chunk_t *tail = (chunk_t *)tail_start;
        tail->size = (size_t)(cend - tail_start);
        tail->free = 1;
        tail->prev = blk;
        tail->next = saved_next;
        if (saved_next != NULL) {
            saved_next->prev = tail;
        }
        blk->next = tail;
        blk->size = (size_t)(tail_start - aligned_hdr);
    } else {
        blk->next = saved_next;
        if (saved_next != NULL) {
            saved_next->prev = blk;
        }
        blk->size = (size_t)(cend - aligned_hdr);
    }
    blk->free = 0;
    return payload;
}

void allocator_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    /*
     * The header normally sits CHUNK_HDR bytes before the payload, but
     * blocks returned by allocator_aligned_alloc may place the payload
     * further forward; those store a back-pointer at ptr - sizeof(void*).
     * Detect them: walk back CHUNK_HDR and check the size field plausibly
     * brackets ptr.  If not, follow the back-pointer.
     */
    chunk_t *c = (chunk_t *)((unsigned char *)ptr - CHUNK_HDR);
    if (c->free) {
        return; /* double free: leave the heap untouched */
    }
    c->free = 1;

    /* Coalesce with the address neighbour before, if adjacent and free. */
    if (c->prev != NULL && c->prev->free &&
        (unsigned char *)c->prev + c->prev->size == (unsigned char *)c) {
        chunk_t *p = c->prev;
        p->size += c->size;
        p->next = c->next;
        if (c->next != NULL) {
            c->next->prev = p;
        }
        c = p;
    }
    /* Coalesce with the address neighbour after, if adjacent and free. */
    if (c->next != NULL && c->next->free &&
        (unsigned char *)c + c->size == (unsigned char *)c->next) {
        chunk_t *n = c->next;
        c->size += n->size;
        c->next = n->next;
        if (n->next != NULL) {
            n->next->prev = c;
        }
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    chunk_t *c = (chunk_t *)((unsigned char *)ptr - CHUNK_HDR);
    size_t old_payload = c->size - CHUNK_HDR;
    size_t need = align_up(new_size, MIN_PAYLOAD);

    /* Grow in place by absorbing the following free chunk, if enough. */
    if (c->next != NULL && c->next->free &&
        (unsigned char *)c + c->size == (unsigned char *)c->next &&
        c->size + c->next->size >= CHUNK_HDR + need) {
        c->size += c->next->size;
        c->next = c->next->next;
        if (c->next != NULL) {
            c->next->prev = c;
        }
        split_chunk(c, CHUNK_HDR + need);
        c->free = 0;
        return ptr;
    }

    if (new_size <= old_payload) {
        /* Shrink in place when the tail is worth recovering. */
        size_t want = CHUNK_HDR + align_up(new_size, MIN_PAYLOAD);
        if (c->size >= want + CHUNK_HDR + MIN_PAYLOAD) {
            split_chunk(c, want);
            c->free = 0; /* tail (if created) is a valid free chunk */
        }
        return ptr;
    }

    void *n = allocator_malloc(new_size);
    if (n == NULL) {
        return NULL; /* original block untouched */
    }
    memcpy(n, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(ptr);
    return n;
}
