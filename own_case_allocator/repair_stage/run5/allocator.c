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

/* Round v up to a multiple of a.  The caller ensures v + a - 1 cannot wrap. */
static size_t round_up(size_t v, size_t a) {
    return (v + a - 1) / a * a;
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
    return b != NULL &&
           (unsigned char *)b >= pool_lo &&
           (unsigned char *)b + HDR_SIZE <= pool_hi &&
           b->magic == BLOCK_MAGIC;
}

static void *alloc_internal(size_t size) {
    size_t need;

    if (size == 0)
        size = MIN_PAYLOAD; /* internal minimum; the API refuses size 0 */
    /* round up to ALIGNMENT, refusing sizes whose rounding would wrap */
    if (size > SIZE_MAX - (ALIGNMENT - 1))
        return NULL;
    size = round_up(size, ALIGNMENT);
    if (size < MIN_PAYLOAD)
        size = MIN_PAYLOAD;

    if (pool_lo == NULL || pool_hi == NULL)
        return NULL;
    if (size > (size_t)(pool_hi - pool_lo))
        return NULL;

    need = size + HDR_SIZE;
    if (need < size) /* header size does not fit in size_t: refuse */
        return NULL;

    for (block_t *b = block_head; b; b = b->next) {
        if (!b->free || b->size < need)
            continue;

        if (b->size - need >= HDR_SIZE + MIN_PAYLOAD) {
            block_t *nb = (block_t *)((unsigned char *)b + need);
            memset(nb, 0, HDR_SIZE);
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

    if (ptr == NULL)
        return;

    b = owner_of(ptr);
    if (!is_valid_block(b) || b->free)
        return;
    if ((unsigned char *)ptr < (unsigned char *)b + HDR_SIZE ||
        (unsigned char *)ptr > (unsigned char *)b + b->size)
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
    uintptr_t base, end;

    pool_lo = NULL;
    pool_hi = NULL;
    block_head = NULL;
    if (pool == NULL || pool_bytes < HDR_SIZE + MIN_PAYLOAD)
        return;

    base = ((uintptr_t)pool + (ALIGNMENT - 1)) & ~(uintptr_t)(ALIGNMENT - 1);
    end = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(ALIGNMENT - 1);
    if (end < base || end - base < (uintptr_t)(HDR_SIZE + MIN_PAYLOAD))
        return;

    pool_lo = (unsigned char *)base;
    pool_hi = (unsigned char *)end;

    block_head = (block_t *)base;
    memset(block_head, 0, HDR_SIZE);
    block_head->size = (size_t)(end - base);
    block_head->free = 1;
    block_head->magic = BLOCK_MAGIC;
}

void *allocator_malloc(size_t size) {
    if (size == 0)
        return NULL; /* a zero-sized request is refused */
    return alloc_internal(size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t eff;
    unsigned char *raw, *aligned;

    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0)
        return NULL;

    /* for a valid alignment this is ALIGNMENT or the alignment itself */
    eff = alignment < ALIGNMENT ? ALIGNMENT : alignment;

    /* worst case: the aligned payload starts up to eff bytes past raw,
       which also covers the 8 bytes reserved for the owner slot */
    if (size > SIZE_MAX - eff)
        return NULL;
    raw = alloc_internal(size + eff);
    if (raw == NULL)
        return NULL;

    aligned = (unsigned char *)round_up((uintptr_t)raw + sizeof(void *), eff);
    set_owner(aligned, owner_of(raw)); /* point at the real owning block */
    return aligned;
}

void allocator_free(void *ptr) {
    free_internal(ptr);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b;
    unsigned char *p = ptr;
    size_t usable;

    if (ptr == NULL) {
        /* behaves like malloc(new_size); a zero-sized request yields NULL */
        if (new_size == 0)
            return NULL;
        return alloc_internal(new_size);
    }
    if (new_size == 0) {
        free_internal(ptr);
        return NULL;
    }

    b = owner_of(ptr);
    if (!is_valid_block(b) || b->free)
        return NULL;
    if (p < (unsigned char *)b + HDR_SIZE ||
        p > (unsigned char *)b + b->size)
        return NULL;

    usable = (size_t)((unsigned char *)b + b->size - p);
    if (usable >= new_size)
        return p; /* already large enough; shrinking keeps the block */

    /* Measure the growth possible in place: this block plus the contiguous
       free blocks that follow it.  The block is only modified when the whole
       request can be satisfied in place, so a failing realloc leaves the
       original block completely unchanged. */
    {
        size_t avail = usable;
        unsigned char *scan_end = (unsigned char *)b + b->size;
        block_t *scan;

        for (scan = b->next;
             scan && scan->free && (unsigned char *)scan == scan_end;
             scan = scan->next) {
            avail += scan->size;
            scan_end += scan->size;
        }

        if (avail >= new_size) {
            while (usable < new_size) {
                block_t *nxt = b->next;
                b->size += nxt->size;
                unlink_block(nxt);
                usable = (size_t)((unsigned char *)b + b->size - p);
            }
            set_owner(p, b); /* owner slot keeps pointing at this block */
            return p;
        }
    }

    /* cannot grow in place: move to a new block */
    {
        void *np = alloc_internal(new_size);
        size_t copy;
        if (np == NULL)
            return NULL; /* the original block is untouched */
        copy = usable < new_size ? usable : new_size;
        memcpy(np, p, copy);
        free_internal(p);
        return np;
    }
}
