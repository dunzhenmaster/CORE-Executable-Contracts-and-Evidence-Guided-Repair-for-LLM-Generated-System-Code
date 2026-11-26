#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Simple first-fit allocator over a caller-provided pool.
 *
 * Every block has a header; all blocks (allocated and free) are kept in an
 * address-ordered doubly-linked list so neighbors can be coalesced on free.
 * The last 8 bytes of the header are an "owner slot": the payload pointer
 * minus 8 always holds the address of the owning block header.  Aligned
 * allocations carve an aligned payload out of a larger raw block and store
 * the raw block's pointer in the slot immediately before the aligned
 * payload, so free/realloc work uniformly for both kinds of pointers.
 *
 * Block sizes and payload offsets are always multiples of ALIGNMENT, so every
 * header stays ALIGNMENT-aligned and every malloc payload is 16-byte aligned.
 * Size 0 is rejected outright (contract: allocation of 0 bytes yields NULL),
 * and invalid alignment requests are rejected before any state is touched.
 */

#define ALIGNMENT 16u
#define HDR_SIZE  48u /* 16-aligned header, incl. 8-byte owner slot */
#define MIN_PAYLOAD 16u
#define BLOCK_MAGIC 0x414C4C42u

typedef struct block {
    size_t size;            /* total block size, header included */
    struct block *prev;     /* neighbors in address-ordered list */
    struct block *next;
    unsigned int free;
    unsigned int magic;
    /* bytes 32..39: padding, bytes 40..47: owner slot (block ptr) */
} block_t;

static unsigned char *pool_lo;
static unsigned char *pool_hi;
static block_t *block_head;

/* round v up to a multiple of a; returns 0 on overflow. */
static int round_up(size_t v, size_t a, size_t *out) {
    if (a == 0) {
        *out = v;
        return 1;
    }
    if (v > SIZE_MAX - (a - 1))
        return 0;
    *out = (v + a - 1) / a * a;
    return 1;
}

static void *payload_of(block_t *b) {
    return (unsigned char *)b + HDR_SIZE;
}

static block_t *block_of(void *payload) {
    return (block_t *)((unsigned char *)payload - HDR_SIZE);
}

static void set_owner(void *payload, block_t *b) {
    memcpy((unsigned char *)payload - sizeof(void *), &b, sizeof(void *));
}

static block_t *owner_of(void *payload) {
    block_t *b;
    memcpy(&b, (unsigned char *)payload - sizeof(void *), sizeof(void *));
    return b;
}

static void link_after(block_t *b, block_t *nb) {
    nb->prev = b;
    nb->next = b->next;
    if (b->next)
        b->next->prev = nb;
    b->next = nb;
}

static void unlink_block(block_t *b) {
    if (b->prev)
        b->prev->next = b->next;
    else
        block_head = b->next;
    if (b->next)
        b->next->prev = b->prev;
    b->prev = b->next = NULL;
}

static int is_valid_block(block_t *b) {
    return b != NULL && pool_lo != NULL &&
           (unsigned char *)b >= pool_lo &&
           (unsigned char *)b <= pool_hi - HDR_SIZE &&
           b->magic == BLOCK_MAGIC;
}

/* Resolve a caller pointer to its live block, or NULL if it is not one. */
static block_t *lookup_live(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;
    block_t *b;

    if (p == NULL || pool_lo == NULL)
        return NULL;
    /* keep the owner slot read inside the pool */
    if (p < pool_lo + sizeof(void *) || p >= pool_hi)
        return NULL;

    b = owner_of(p);
    if (!is_valid_block(b) || b->free)
        return NULL;
    /* the payload must lie inside [payload_of(b), end-of-block) */
    if (p < (unsigned char *)b + HDR_SIZE ||
        p >= (unsigned char *)b + b->size)
        return NULL;
    return b;
}

static void *alloc_internal(size_t size) {
    size_t need;

    if (block_head == NULL || size == 0)
        return NULL;
    if (!round_up(size, ALIGNMENT, &size))
        return NULL;
    if (size < MIN_PAYLOAD)
        size = MIN_PAYLOAD;
    if (size > SIZE_MAX - HDR_SIZE)
        return NULL;
    need = size + HDR_SIZE;
    if (need > (size_t)(pool_hi - pool_lo))
        return NULL;

    for (block_t *b = block_head; b; b = b->next) {
        if (!b->free || b->size < need)
            continue;

        if (b->size - need >= HDR_SIZE + MIN_PAYLOAD) {
            block_t *nb = (block_t *)((unsigned char *)b + need);
            memset(nb, 0, sizeof(*nb));
            nb->size = b->size - need;
            nb->free = 1;
            nb->magic = BLOCK_MAGIC;
            link_after(b, nb);
            b->size = need;
        }

        b->free = 0;
        set_owner(payload_of(b), b);
        return payload_of(b);
    }
    return NULL;
}

static void free_internal(void *ptr) {
    block_t *b;

    b = lookup_live(ptr);
    if (b == NULL)
        return;

    b->free = 1;

    /* merge with next neighbor if adjacent and free */
    if (b->next && b->next->free &&
        (unsigned char *)b + b->size == (unsigned char *)b->next) {
        b->size += b->next->size;
        unlink_block(b->next);
    }
    /* merge with previous neighbor if adjacent and free */
    if (b->prev && b->prev->free &&
        (unsigned char *)b->prev + b->prev->size == (unsigned char *)b) {
        b->prev->size += b->size;
        unlink_block(b);
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    unsigned char *base, *end;

    pool_lo = NULL;
    pool_hi = NULL;
    block_head = NULL;
    if (pool == NULL || pool_bytes < HDR_SIZE + MIN_PAYLOAD)
        return;

    base = (unsigned char *)(((uintptr_t)pool + (ALIGNMENT - 1)) &
                             ~(uintptr_t)(ALIGNMENT - 1));
    end = (unsigned char *)((uintptr_t)pool + pool_bytes);
    end = (unsigned char *)((uintptr_t)end & ~(uintptr_t)(ALIGNMENT - 1));
    if (end <= base || (size_t)(end - base) < HDR_SIZE + MIN_PAYLOAD)
        return;

    pool_lo = base;
    pool_hi = end;

    block_head = (block_t *)base;
    memset(block_head, 0, sizeof(*block_head));
    block_head->size = (size_t)(end - base);
    block_head->free = 1;
    block_head->magic = BLOCK_MAGIC;
}

void *allocator_malloc(size_t size) {
    return alloc_internal(size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t slack, req;
    unsigned char *raw, *aligned;
    uintptr_t v;

    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment == 0)
        return NULL;
    if ((alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    if (size == 0)
        return NULL;

    /*
     * The payload of the raw block starts 8 bytes in (so the owner slot always
     * sits inside the block), hence at most `alignment` bytes can be lost to
     * alignment padding before the usable area: requesting size + alignment
     * always leaves room for the whole requested range.
     */
    slack = alignment;
    if (size > SIZE_MAX - slack)
        return NULL;
    req = size + slack;

    raw = alloc_internal(req);
    if (raw == NULL)
        return NULL;

    v = (uintptr_t)raw + sizeof(void *);
    aligned = (unsigned char *)((v + (alignment - 1)) & ~(uintptr_t)(alignment - 1));
    /* the aligned range must fit inside the raw block's payload */
    {
        block_t *b = block_of(raw);
        size_t off = (size_t)(aligned - raw);
        size_t payload = b->size - HDR_SIZE;

        if (off < sizeof(void *) || off > slack || off + size > payload) {
            /* cannot represent the request: undo, leave no state behind */
            free_internal(raw);
            return NULL;
        }
        set_owner(aligned, b);
    }
    return aligned;
}

void allocator_free(void *ptr) {
    free_internal(ptr);
}

/*
 * Try to make `new_size` bytes available at `p` by merging the free blocks
 * that directly follow its block.  Returns the resulting usable byte count
 * measured from `p`.
 *
 * The merge is only committed when the request can actually be satisfied:
 * a realloc that cannot grow (and may then fail to move) must leave the
 * original block and the free list exactly as they were.  Swallowing free
 * neighbours and *then* reporting failure would permanently destroy all the
 * free space that was absorbed, starving every later allocation.
 */
static size_t grow_in_place(block_t *b, unsigned char *p, size_t new_size) {
    size_t off = (size_t)(p - (unsigned char *)b);
    size_t usable = b->size - off;
    block_t *last;
    size_t merged;

    if (usable >= new_size)
        return usable;

    /* plan: how far could this block reach into its free neighbors? */
    last = b;
    merged = b->size;
    while (merged - off < new_size) {
        block_t *nxt = last->next;

        if (nxt == NULL || !nxt->free ||
            (unsigned char *)last + last->size != (unsigned char *)nxt)
            break;
        merged += nxt->size;
        last = nxt;
    }
    if (merged - off < new_size)
        return usable; /* cannot be satisfied in place: nothing was changed */

    /* commit the planned merge of the run of free blocks b->next .. last */
    {
        block_t *stop = last->next;
        block_t *nxt = b->next;

        b->size = merged;
        while (nxt != stop) {
            block_t *after = nxt->next;
            unlink_block(nxt);
            nxt = after;
        }
    }
    return merged - off;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b;
    unsigned char *p = (unsigned char *)ptr;
    size_t usable;

    if (ptr == NULL)
        return alloc_internal(new_size); /* size 0 -> NULL, like malloc(0) */
    if (new_size == 0) {
        free_internal(ptr);
        return NULL;
    }

    b = lookup_live(ptr);
    if (b == NULL)
        return NULL;

    usable = grow_in_place(b, p, new_size);
    if (usable >= new_size) {
        set_owner(p, b); /* owner slot unchanged; keeps working */
        return p;
    }

    /* cannot grow in place: move */
    {
        void *np = alloc_internal(new_size);
        size_t copy;
        if (np == NULL)
            return NULL; /* original block untouched */
        copy = usable < new_size ? usable : new_size;
        memcpy(np, p, copy);
        free_internal(p);
        return np;
    }
}
