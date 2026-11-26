#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * First-fit allocator over a caller-provided pool.
 *
 * Every block lives inside the pool and is kept in an address-ordered
 * doubly-linked list, so neighbours can be coalesced on free.  A block header
 * is HDR_SIZE bytes; the last 8 bytes of it are an "owner slot" holding the
 * address of the block header that owns the payload immediately after it, so
 * free()/realloc() can recover the owner from any payload pointer, including
 * an aligned payload that sits deeper inside its block.
 *
 * Every allocation carves the chosen free block down to exactly what is needed
 * and hands the surplus back to the free list (as a leading block, a trailing
 * block, or by folding slack too small to be a block into the used block).  No
 * path may therefore grow one block at the expense of the rest of the pool.
 */

#define ALIGNMENT   16u                        /* all sizes/offsets are multiples */
#define HDR_SIZE    48u                        /* 16-aligned, incl. owner slot */
#define MIN_PAYLOAD 16u
#define MIN_BLOCK   (HDR_SIZE + MIN_PAYLOAD)   /* smallest block we ever create */
#define BLOCK_MAGIC 0x414C4C42u

typedef struct block {
    size_t size;            /* total block size, header included */
    struct block *prev;     /* neighbours in address-ordered list */
    struct block *next;
    unsigned int free;
    unsigned int magic;
    /* bytes 32..39: padding, bytes 40..47: owner slot (block ptr) */
} block_t;

static unsigned char *pool_lo;
static unsigned char *pool_hi;
static block_t *block_head;

static size_t round_up(size_t v, size_t a) {
    return (v + a - 1) / a * a;
}

static size_t pool_size(void) {
    if (pool_lo == NULL || pool_hi == NULL || pool_hi <= pool_lo)
        return 0;
    return (size_t)(pool_hi - pool_lo);
}

static unsigned char *block_payload(block_t *b) {
    return (unsigned char *)b + HDR_SIZE;
}

/* An alignment is usable only if it is a power of two and a multiple of
 * sizeof(void *).  0, 1, 3, 5, 6, 12, 20, 24 ... are all rejected here. */
static int alignment_is_valid(size_t alignment) {
    return alignment != 0 &&
           (alignment & (alignment - 1)) == 0 &&
           alignment % sizeof(void *) == 0;
}

static void set_owner(void *payload, block_t *b) {
    memcpy((unsigned char *)payload - sizeof(void *), &b, sizeof(void *));
}

static block_t *owner_of(void *payload) {
    block_t *b;
    memcpy(&b, (unsigned char *)payload - sizeof(void *), sizeof(void *));
    return b;
}

static void init_block(unsigned char *at, size_t size, int is_free) {
    block_t *b = (block_t *)at;

    memset(b, 0, HDR_SIZE);
    b->size = size;
    b->free = is_free ? 1u : 0u;
    b->magic = BLOCK_MAGIC;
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

/* A block pointer recovered from an owner slot is trusted only if it points at
 * a 16-aligned header fully inside the pool that still carries our magic and a
 * sane size. */
static int block_is_sane(block_t *b) {
    unsigned char *p = (unsigned char *)b;
    unsigned char *lo = pool_lo;
    unsigned char *hi = pool_hi;

    if (b == NULL || lo == NULL || hi == NULL)
        return 0;
    if (p < lo || p > hi)
        return 0;
    if (((uintptr_t)p & (uintptr_t)(ALIGNMENT - 1)) != 0)
        return 0;
    if ((size_t)(hi - p) < HDR_SIZE)
        return 0;
    if (b->magic != BLOCK_MAGIC)
        return 0;
    if (b->size < MIN_BLOCK)
        return 0;
    if ((b->size & (size_t)(ALIGNMENT - 1)) != 0)
        return 0;
    if (b->size > (size_t)(hi - p))
        return 0;
    return 1;
}

/* Merge b with its successor when that successor is free and adjacent. */
static void coalesce_with_next(block_t *b) {
    block_t *nb = b->next;

    if (nb != NULL && nb->free &&
        (unsigned char *)b + b->size == (unsigned char *)nb) {
        b->size += nb->size;
        unlink_block(nb);
    }
}

static void free_block(block_t *b) {
    block_t *pv;

    b->free = 1;
    coalesce_with_next(b);
    pv = b->prev;
    if (pv != NULL && pv->free &&
        (unsigned char *)pv + pv->size == (unsigned char *)b) {
        pv->size += b->size;
        unlink_block(b);
    }
}

/* Hand [p + need, end of b) back to the free list.  `need` is already rounded
 * to ALIGNMENT and p + need is a valid block boundary. */
static void trim_tail(block_t *b, unsigned char *p, size_t need) {
    unsigned char *cut = p + need;
    unsigned char *bend = (unsigned char *)b + b->size;
    block_t *nb;

    if (cut >= bend)
        return;
    if ((size_t)(bend - cut) < MIN_BLOCK)
        return; /* too small to be a block: let the used block keep it */

    init_block(cut, (size_t)(bend - cut), 1);
    b->size = (size_t)(cut - (unsigned char *)b);

    nb = (block_t *)cut;
    nb->prev = b;
    nb->next = b->next;
    if (b->next)
        b->next->prev = nb;
    b->next = nb;
    coalesce_with_next(nb);
}

/* First fit for a payload of `payload_need` bytes aligned to `alignment`.
 * Both arguments are already validated/normalised by the callers. */
static void *carve_payload(size_t payload_need, size_t alignment) {
    block_t *b;

    if (payload_need < MIN_PAYLOAD || alignment < ALIGNMENT)
        return NULL;
    if (payload_need > pool_size())
        return NULL;

    for (b = block_head; b != NULL; b = b->next) {
        unsigned char *bstart = (unsigned char *)b;
        unsigned char *bend;
        unsigned char *payload;
        unsigned char *p;
        unsigned char *astart;
        unsigned char *cut;
        block_t *ub;
        block_t *prev;
        block_t *nxt;
        block_t *chain[3];
        block_t *left;
        uintptr_t base, rem, delta;
        size_t avail, lead, mid, trail;
        int cn, i;

        if (!b->free || b->size < MIN_BLOCK)
            continue;

        bend = bstart + b->size;
        payload = block_payload(b);

        /* First address at or after the natural payload that is aligned. */
        base = (uintptr_t)payload;
        rem = base & (uintptr_t)(alignment - 1);
        delta = rem ? (uintptr_t)alignment - rem : 0;
        avail = (size_t)(bend - payload);
        if (delta > avail)
            continue;
        p = (unsigned char *)(base + delta);
        if ((size_t)(bend - p) < payload_need)
            continue;

        /* Leading slack becomes its own free block when it is big enough,
         * otherwise it is folded into the used block. */
        if (p - HDR_SIZE >= bstart + MIN_BLOCK) {
            astart = p - HDR_SIZE;
            lead = (size_t)(astart - bstart);
        } else {
            astart = bstart;
            lead = 0;
        }

        /* Trailing slack likewise, except that it must be splittable. */
        cut = p + payload_need;
        trail = (size_t)(bend - cut);
        if (trail < MIN_BLOCK)
            trail = 0;
        mid = trail ? (size_t)(cut - astart) : (size_t)(bend - astart);

        prev = b->prev;
        nxt = b->next;
        unlink_block(b);

        cn = 0;
        if (lead) {
            init_block(bstart, lead, 1);
            chain[cn++] = b;
        }
        init_block(astart, mid, 0);
        ub = (block_t *)astart;
        chain[cn++] = ub;
        if (trail) {
            init_block(cut, trail, 1);
            chain[cn++] = (block_t *)cut;
        }

        left = prev;
        if (left == NULL)
            block_head = chain[0];
        for (i = 0; i < cn; i++) {
            chain[i]->prev = left;
            if (left)
                left->next = chain[i];
            left = chain[i];
        }
        left->next = nxt;
        if (nxt)
            nxt->prev = left;

        set_owner(p, ub);
        return p;
    }
    return NULL;
}

/* Make the block that owns p hold at least `need` usable bytes without moving
 * it.  Returns 1 on success, 0 when the contiguous free space after the block
 * is insufficient (in which case nothing has been modified). */
static int grow_in_place(block_t *b, unsigned char *p, size_t need) {
    unsigned char *bend = (unsigned char *)b + b->size;
    unsigned char *reach = bend;
    block_t *nb;

    /* Total reachable extent: our block plus the run of contiguous free
     * successors.  Check before touching anything so failure is a no-op. */
    for (nb = b->next; nb != NULL && nb->free && (unsigned char *)nb == reach;
         nb = nb->next)
        reach += nb->size;
    if ((size_t)(reach - p) < need)
        return 0;

    while (bend < p + need) {
        nb = b->next;
        b->size += nb->size;
        unlink_block(nb);
        bend = (unsigned char *)b + b->size;
    }
    trim_tail(b, p, need); /* release whatever we did not need */
    return 1;
}

void allocator_init(void *pool, size_t pool_bytes) {
    unsigned char *base, *end;
    size_t size;

    pool_lo = NULL;
    pool_hi = NULL;
    block_head = NULL;

    if (pool == NULL || pool_bytes < MIN_BLOCK)
        return;
    if ((uintptr_t)pool > UINTPTR_MAX - (uintptr_t)pool_bytes)
        return;

    base = (unsigned char *)round_up((uintptr_t)pool, ALIGNMENT);
    end = (unsigned char *)(((uintptr_t)pool + (uintptr_t)pool_bytes) &
                            ~(uintptr_t)(ALIGNMENT - 1));
    if (end <= base)
        return;
    size = (size_t)(end - base);
    if (size < MIN_BLOCK)
        return;

    pool_lo = base;
    pool_hi = end;

    init_block(base, size, 1);
    block_head = (block_t *)base;
}

void *allocator_malloc(size_t size) {
    size_t need;

    if (size == 0)
        return NULL;
    if (size > SIZE_MAX - (size_t)(ALIGNMENT - 1))
        return NULL;

    need = round_up(size, ALIGNMENT);
    if (need < MIN_PAYLOAD)
        need = MIN_PAYLOAD;
    return carve_payload(need, ALIGNMENT);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t need, eff;

    if (!alignment_is_valid(alignment))
        return NULL;
    if (size == 0)
        return NULL;
    if (size > SIZE_MAX - (size_t)(ALIGNMENT - 1))
        return NULL;

    need = round_up(size, ALIGNMENT);
    if (need < MIN_PAYLOAD)
        need = MIN_PAYLOAD;
    /* Never ask for a weaker alignment than the payload offsets we use. */
    eff = alignment < ALIGNMENT ? ALIGNMENT : alignment;
    return carve_payload(need, eff);
}

void allocator_free(void *ptr) {
    block_t *b;

    if (ptr == NULL)
        return;

    b = owner_of(ptr);
    if (!block_is_sane(b) || b->free)
        return;
    if ((unsigned char *)ptr < (unsigned char *)b + HDR_SIZE)
        return;
    if ((unsigned char *)ptr >= (unsigned char *)b + b->size)
        return;

    free_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b;
    unsigned char *p = (unsigned char *)ptr;
    size_t need, usable;

    if (ptr == NULL)
        return allocator_malloc(new_size); /* NULL for new_size == 0 */
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - (size_t)(ALIGNMENT - 1))
        return NULL;

    b = owner_of(ptr);
    if (!block_is_sane(b) || b->free)
        return NULL;
    if (p < (unsigned char *)b + HDR_SIZE)
        return NULL;
    if (p >= (unsigned char *)b + b->size)
        return NULL;

    need = round_up(new_size, ALIGNMENT);
    if (need < MIN_PAYLOAD)
        need = MIN_PAYLOAD;

    usable = (size_t)((unsigned char *)b + b->size - p);

    if (need <= usable) {
        trim_tail(b, p, need); /* shrink in place, release the surplus */
        return p;
    }
    if (grow_in_place(b, p, need))
        return p;

    /* Cannot grow in place: move, keeping the old block intact on failure. */
    {
        void *np = allocator_malloc(new_size);
        size_t copy;

        if (np == NULL)
            return NULL;
        copy = usable < new_size ? usable : new_size;
        memcpy(np, p, copy);
        allocator_free(p);
        return np;
    }
}
