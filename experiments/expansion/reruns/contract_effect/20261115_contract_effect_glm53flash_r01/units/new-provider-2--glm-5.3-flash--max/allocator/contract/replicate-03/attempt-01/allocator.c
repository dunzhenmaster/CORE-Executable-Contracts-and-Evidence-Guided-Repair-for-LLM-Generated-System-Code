/* allocator.c - fixed-pool allocator implementing contract.md.
 *
 * Design: address-ordered implicit free list of blocks laid out as
 *   [header_t][payload ...]
 * where header_t carries {next, size} and size is the payload capacity
 * (multiple of 8, >= MIN_BLOCK). All bookkeeping lives inside the pool (the
 * free list itself is embedded in the pool) plus fixed statics owned by this
 * module. No system allocator, no threads, no signals/atomics/barriers, no
 * filesystem.
 */

#include "allocator.h"

#include <stdint.h>

/* ---- configuration (contract.md rule 1: fixed statics + pool only) ------- */

#define POOL_ALIGN  ((size_t)sizeof(void *))      /* 8 on 64-bit */
#define MIN_BLOCK   ((size_t)32u)                 /* minimum payload capacity */
#define HDR_SIZE    ((size_t)sizeof(header_t))

typedef struct header {
    struct header *next;                          /* next free block, NULL-terminated */
    size_t         size;                          /* payload capacity, mult of 8, >= MIN_BLOCK */
} header_t;

_Static_assert(sizeof(header_t) == 2 * sizeof(void *), "header layout");
_Static_assert(_Alignof(header_t) <= POOL_ALIGN, "header alignment");
_Static_assert(MIN_BLOCK >= HDR_SIZE + sizeof(void *), "min block holds header + user data");

/* ---- module state -------------------------------------------------------- */

static unsigned char *pool_base = NULL;           /* first pool byte */
static unsigned char *pool_end  = NULL;           /* one past last pool byte */
static header_t      *free_head  = NULL;         /* address-ordered free list */

/* ---- helpers ------------------------------------------------------------- */

static size_t align_up(size_t n, size_t a) {
    return (n + a - 1u) & ~(a - 1u);
}

static int pool_contains(const unsigned char *p) {
    return p >= pool_base && p < pool_end;
}

/* Cheap bogosity filter for pointers handed to free/realloc. */
static int node_ok(const header_t *h) {
    return pool_contains((const unsigned char *)h) &&
           ((size_t)(uintptr_t)h % POOL_ALIGN) == 0u &&
           h->size >= MIN_BLOCK &&
           (size_t)(pool_end - (const unsigned char *)h) >= HDR_SIZE + h->size;
}

/* ---- init (contract.md rule 1) ------------------------------------------- */

void allocator_init(void *pool, size_t pool_bytes) {
    pool_base = NULL;
    pool_end  = NULL;
    free_head = NULL;

    if (pool == NULL) {
        return;
    }

    unsigned char *base = (unsigned char *)pool;
    uintptr_t first = align_up((size_t)(uintptr_t)base, POOL_ALIGN);
    uintptr_t last  = (uintptr_t)(base + pool_bytes) & ~(uintptr_t)(POOL_ALIGN - 1u);

    if (first < (uintptr_t)base || last < first || last - first < MIN_BLOCK) {
        return;                                   /* pool unusable: stay inert */
    }

    pool_base = base;
    pool_end  = base + pool_bytes;

    header_t *h = (header_t *)(void *)first;      /* single free block */
    h->next = NULL;
    h->size = (size_t)(last - first);             /* exact, multiple of 8 */
    free_head = h;
}

/* ---- malloc (contract.md rule 2) ------------------------------------------ */

void *allocator_malloc(size_t size) {
    return allocator_aligned_alloc(POOL_ALIGN, size);
}

/* ---- aligned_alloc (contract.md rules 3, 4, 7) ---------------------------- */

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (free_head == NULL || size == 0u) {
        return NULL;
    }
    if (alignment == 0u ||
        (alignment & (alignment - 1u)) != 0u ||   /* power of two */
        alignment % sizeof(void *) != 0u) {       /* multiple of sizeof(void*) */
        return NULL;
    }

    const size_t align = (alignment > POOL_ALIGN) ? alignment : POOL_ALIGN;
    const size_t eff    = (size > MIN_BLOCK) ? size : MIN_BLOCK;
    if (eff > SIZE_MAX - (align - 1u)) {
        return NULL;                              /* rounding would overflow */
    }
    const size_t padded      = align_up(eff, POOL_ALIGN);
    const size_t alloc_units = HDR_SIZE + padded; /* header + payload */
    if (alloc_units < padded) {
        return NULL;                              /* overflow */
    }

    /* First fit over the address-ordered free list. */
    header_t **link = &free_head;
    for (header_t *h = free_head; h != NULL; h = h->next) {
        /* Payload must start at R = align_up(h + HDR, align); the block
         * header then sits at R - HDR, i.e. pad bytes into this free block. */
        const size_t p_addr = (size_t)(uintptr_t)h + HDR_SIZE;
        const size_t pad    = align_up(p_addr, align) - p_addr;

        /* Rule 4: pad + alloc_units must fit inside this free block's payload
         * so the carved block (and a tail header) never touch the neighbour. */
        if (pad > h->size || h->size - pad < alloc_units) {
            link = &h->next;
            continue;
        }

        header_t *hb   = (header_t *)((unsigned char *)h + pad);
        const size_t rest = h->size - pad - alloc_units;

        if (rest >= MIN_BLOCK) {
            /* Split: the tail stays free and takes h's place in the list. */
            header_t *tail = (header_t *)((unsigned char *)hb + alloc_units);
            tail->next = h->next;
            tail->size = rest;
            *link = tail;
            hb->size = alloc_units - HDR_SIZE;
        } else {
            /* Remainder too small for a block: fold it into this allocation. */
            hb->size = h->size - pad;
            *link = h->next;                      /* just unlink h */
        }
        return (void *)((unsigned char *)hb + HDR_SIZE);   /* == R, aligned */
    }

    return NULL;                                  /* rule 7: OOM, list untouched */
}

/* ---- free (contract.md rules 5, 8) ---------------------------------------- */

void allocator_free(void *ptr) {
    if (ptr == NULL || pool_base == NULL) {       /* rule 5: free(NULL) no-op */
        return;
    }

    header_t *h = (header_t *)ptr - 1;
    if (!node_ok(h)) {
        return;
    }

    /* Insert keeping the list address-ordered, then coalesce both ways. */
    header_t **link = &free_head;
    while (*link != NULL && *link < h) {
        link = &(*link)->next;
    }
    h->next = *link;
    *link = h;

    if (h->next != NULL &&
        (unsigned char *)h + HDR_SIZE + h->size == (unsigned char *)h->next) {
        h->size += HDR_SIZE + h->next->size;
        h->next = h->next->next;
    }
    header_t *prev = NULL;
    for (header_t *p = free_head; p != h; p = p->next) {
        prev = p;
    }
    if (prev != NULL &&
        (unsigned char *)prev + HDR_SIZE + prev->size == (unsigned char *)h) {
        prev->size += HDR_SIZE + h->size;
        prev->next = h->next;
    }
}

/* ---- realloc (contract.md rule 6) ------------------------------------------ */

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {                            /* rule 6: like malloc */
        return allocator_malloc(new_size);
    }
    if (new_size == 0u) {                         /* rule 6: free and return NULL */
        allocator_free(ptr);
        return NULL;
    }

    if (pool_base == NULL) {
        return NULL;
    }
    header_t *h = (header_t *)ptr - 1;
    if (!node_ok(h)) {
        return NULL;                              /* foreign/stale pointer */
    }

    const size_t old_size = h->size;              /* preserved capacity */
    if (new_size <= old_size) {
        return ptr;                               /* fits in place */
    }
    if (new_size > SIZE_MAX - (POOL_ALIGN - 1u)) {
        return NULL;                              /* unsatisfiable, original untouched */
    }
    const size_t new_units = align_up(new_size, POOL_ALIGN);

    /* Grow in place only when a free block starts exactly at our payload end;
     * otherwise bytes between could belong to live blocks (rule 4). */
    header_t **link = &free_head;
    while (*link != NULL && *link < h) {
        link = &(*link)->next;
    }
    header_t *next = *link;
    if (next != NULL &&
        (unsigned char *)next == (unsigned char *)h + HDR_SIZE + old_size) {
        const size_t avail = HDR_SIZE + next->size;
        const size_t need  = new_units - old_size;
        if (avail >= need) {
            const size_t rest = avail - need;     /* leftover incl. tail header */
            if (rest >= HDR_SIZE + MIN_BLOCK) {
                header_t *tail = (header_t *)((unsigned char *)h + HDR_SIZE + new_units);
                tail->next = next->next;
                tail->size = rest - HDR_SIZE;
                *link = tail;                     /* splice tail before next */
            } else {
                *link = next->next;               /* consume the whole neighbour */
            }
            h->size = new_units;
            return ptr;
        }
    }

    /* Move: rule 6 guarantees the first min(old,new) bytes are preserved and
     * that on failure the original block is left unchanged. */
    void *np = allocator_malloc(new_size);
    if (np == NULL) {
        return NULL;
    }
    unsigned char *dst = (unsigned char *)np;
    unsigned char *src = (unsigned char *)ptr;
    size_t i = old_size;                          /* regions are disjoint */
    while (i > 0u) {
        i -= 1u;
        dst[i] = src[i];
    }
    allocator_free(ptr);
    return np;
}
