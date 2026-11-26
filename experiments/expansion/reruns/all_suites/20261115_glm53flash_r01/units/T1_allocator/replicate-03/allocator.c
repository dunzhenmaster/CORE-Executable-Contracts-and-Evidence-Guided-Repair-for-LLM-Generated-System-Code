#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool first-fit allocator with boundary tags (Knuth-style).
 *
 * Pool layout after allocator_init():
 *
 *   [ g_head sentinel | block 1 | block 2 | ... | g_tail sentinel ]
 *
 * g_head is one cell {size = 0, status = FREE} that is never handed
 * out; the cell right after it acts as its phantom footer.  g_tail is
 * one cell {size = 0, status = BUSY} marking the end of the heap.
 * Every real block is
 *
 *   [ header cell | payload ... | footer cell ]
 *
 * where a cell is {size_t size; size_t status} and `size` counts
 * payload bytes only.  The footer mirrors the header, so the left
 * neighbour of any block is reachable in O(1) and free() can join up
 * to three blocks on the spot.  Payload starts one cell past the
 * header, so ordinary allocations are 8-byte aligned; stricter
 * alignments are served by back-padding one extra header cell inside
 * a free block.  All block sizes are multiples of 8 and all
 * bookkeeping lives inside the pool; no system allocator is used.
 */

#define ALIGNMENT ((size_t)8)
#define ST_FREE   ((size_t)0)
#define ST_BUSY   ((size_t)1)

typedef struct {
    size_t size;   /* payload bytes of the block this cell describes */
    size_t status; /* ST_FREE or ST_BUSY */
} cell_t;

#define CELL      (sizeof(cell_t))
#define OVERHEAD  (2 * CELL)              /* header + footer per block        */
#define MIN_BLOCK (2 * CELL + OVERHEAD)   /* smallest standalone block: 4 cells */

static cell_t *g_head; /* start sentinel (size 0, FREE) */
static cell_t *g_tail; /* end sentinel   (size 0, BUSY) */

/* ---------- raw cell arithmetic ---------- */

static cell_t *footer_of(cell_t *h) {
    return (cell_t *)((char *)h + CELL + h->size);
}

static cell_t *next_of(cell_t *h) {
    return (cell_t *)((char *)h + CELL + h->size + CELL);
}

static cell_t *prev_of(cell_t *h) {
    cell_t *f = (cell_t *)((char *)h - CELL);
    return (cell_t *)((char *)f - CELL - f->size);
}

static void *payload_of(cell_t *h) {
    return (char *)h + CELL;
}

static cell_t *cell_of(void *payload) {
    return (cell_t *)((char *)payload - CELL);
}

/* ---------- size helpers ---------- */

static size_t align_up(size_t n) {
    return (n + (ALIGNMENT - 1)) & ~(ALIGNMENT - 1);
}

static size_t is_pow2(size_t n) {
    return n != 0 && (n & (n - 1)) == 0;
}

static size_t block_bytes(size_t payload) {
    return payload + OVERHEAD;
}

/* ---------- cell updates ---------- */

static void write_footer(cell_t *h) {
    cell_t *f = footer_of(h);
    f->size = h->size;
    f->status = h->status;
}

static void set_busy(cell_t *h) {
    h->status = ST_BUSY;
    write_footer(h);
}

/*
 * Extend the free block x so that it ends right before `after`, the
 * header cell following the region being absorbed.
 */
static void join_free(cell_t *x, cell_t *after) {
    x->size = (size_t)((char *)after - (char *)x) - OVERHEAD;
    x->status = ST_FREE;
    write_footer(x);
}

/*
 * Split the free block h so that it spans exactly `span` bytes; the
 * tail becomes a standalone free block.  Callers guarantee the
 * remainder can hold its own header and footer.
 */
static void split_free(cell_t *h, size_t span) {
    cell_t *rem = (cell_t *)((char *)h + span);

    rem->size = h->size - span;
    rem->status = ST_FREE;
    write_footer(rem); /* lands exactly on h's old footer */

    h->size = span - OVERHEAD;
    h->status = ST_FREE;
    write_footer(h);
}

/*
 * Same, but h stays BUSY (used when shrinking an allocation).  The
 * new tail block is merged with its right neighbour when that one is
 * free, preserving the "no two adjacent free blocks" invariant.
 */
static void split_busy(cell_t *h, size_t span) {
    cell_t *rem = (cell_t *)((char *)h + span);
    cell_t *next;

    rem->size = h->size - span;
    rem->status = ST_FREE;
    write_footer(rem);

    h->size = span - OVERHEAD;
    write_footer(h);

    next = next_of(rem);
    if (next < g_tail && next->status == ST_FREE) {
        join_free(rem, next_of(next));
    }
}

/* Merge a freshly freed block with its free neighbours. */
static void coalesce(cell_t *h) {
    cell_t *next = next_of(h);

    if (next < g_tail && next->status == ST_FREE) {
        join_free(h, next_of(next));
    }
    if (h != next_of(g_head)) {
        cell_t *prev = prev_of(h);
        if (prev->status == ST_FREE) {
            join_free(prev, next_of(h));
        }
    }
}

/*
 * Turn a free block whose capacity is at least `span` total bytes
 * into a BUSY block handing out `span - OVERHEAD` payload bytes,
 * splitting off a tail free block when the remainder can stand alone.
 */
static void *carve(cell_t *h, size_t span) {
    if (block_bytes(h->size) - span >= MIN_BLOCK) {
        split_free(h, span);
    }
    set_busy(h);
    return payload_of(h);
}

/*
 * Map a pointer handed out by this allocator back to its block
 * header, cheaply rejecting foreign, interior and stale pointers via
 * the mirrored header/footer pair.
 */
static cell_t *valid_busy_cell(void *ptr) {
    cell_t *h, *f;

    if (ptr == NULL || g_head == NULL) {
        return NULL;
    }
    if (((uintptr_t)ptr & (ALIGNMENT - 1)) != 0) {
        return NULL; /* every handout is 8-byte aligned */
    }
    h = cell_of(ptr);
    if (h <= g_head || h >= g_tail) {
        return NULL; /* outside the managed heap */
    }
    if (h->status != ST_BUSY) {
        return NULL; /* double free */
    }
    if (h->size < ALIGNMENT || (h->size & (ALIGNMENT - 1)) != 0) {
        return NULL; /* payload sizes are multiples of 8 */
    }
    f = footer_of(h);
    if (f >= g_tail || f->size != h->size || f->status != ST_BUSY) {
        return NULL;
    }
    return h;
}

/* ---------- public API ---------- */

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t base, first, end, tail;
    cell_t *b;

    g_head = NULL;
    g_tail = NULL;

    /* Smallest usable heap: head sentinel + one minimal block
     * (4 cells) + tail sentinel = 6 cells. */
    if (pool == NULL || pool_bytes < 6 * CELL) {
        return; /* unusable pool: every later allocation fails */
    }

    base = (uintptr_t)pool;
    first = (base + (ALIGNMENT - 1)) & ~(uintptr_t)(ALIGNMENT - 1);
    end = (base + pool_bytes) & ~(uintptr_t)(ALIGNMENT - 1);
    if (first > end || end - first < 6 * CELL) {
        return; /* too small once 8-byte aligned */
    }

    memset(pool, 0, pool_bytes); /* deterministic start */

    g_head = (cell_t *)first;
    g_head->size = 0;
    g_head->status = ST_FREE;

    tail = end - CELL;
    g_tail = (cell_t *)tail;
    g_tail->size = 0;
    g_tail->status = ST_BUSY;

    /* One big free block spanning everything between the sentinels. */
    b = next_of(g_head);
    b->size = (size_t)(tail - (uintptr_t)payload_of(b)) - CELL;
    b->status = ST_FREE;
    write_footer(b);
}

void *allocator_malloc(size_t size) {
    cell_t *h;
    size_t payload, span;

    if (g_head == NULL) {
        return NULL;
    }
    if (size == 0) {
        size = 1; /* hand out a minimal live block */
    }
    payload = align_up(size);
    if (payload < size) {
        return NULL; /* size_t overflow */
    }
    span = block_bytes(payload);
    if (span < payload) {
        return NULL; /* size_t overflow */
    }

    for (h = next_of(g_head); h < g_tail; h = next_of(h)) {
        if (h->status == ST_FREE && block_bytes(h->size) >= span) {
            return carve(h, span);
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    cell_t *h;
    size_t payload, span;

    if (g_head == NULL) {
        return NULL;
    }
    if (!is_pow2(alignment)) {
        return NULL; /* alignment must be a power of two */
    }
    if (alignment <= ALIGNMENT) {
        /* Ordinary payloads already carry ALIGNMENT alignment. */
        return allocator_malloc(size);
    }
    if (alignment > (size_t)((char *)g_tail - (char *)g_head)) {
        return NULL; /* can never fit; also keeps the maths below safe */
    }
    if (size == 0) {
        size = 1;
    }
    payload = align_up(size);
    if (payload < size) {
        return NULL;
    }
    span = block_bytes(payload);
    if (span < payload) {
        return NULL;
    }

    for (h = next_of(g_head); h < g_tail; h = next_of(h)) {
        uintptr_t base, target;
        size_t total, skip;

        if (h->status != ST_FREE) {
            continue;
        }
        total = block_bytes(h->size);
        base = (uintptr_t)payload_of(h);
        target = (base + (alignment - 1)) & ~(uintptr_t)(alignment - 1);

        if (target == base) {
            /* Block payload is already aligned: use it directly. */
            if (total >= span) {
                return carve(h, span);
            }
            continue;
        }

        /* Back-pad: the user header will sit at target - CELL, so the
         * target must clear both h's header cell and the runoff
         * block's own header+footer; overshoot as needed. */
        if (target - base < OVERHEAD) {
            while (target - base < OVERHEAD + ALIGNMENT) {
                target += alignment;
            }
        }
        skip = (size_t)(target - base);

        /* Need skip + span <= total, computed without overflow. */
        if (total < span || skip > total - span) {
            continue;
        }

        split_free(h, skip);            /* leading runoff stays FREE */
        return carve(next_of(h), span); /* payload lands exactly on target */
    }
    return NULL;
}

void allocator_free(void *ptr) {
    cell_t *h;

    h = valid_busy_cell(ptr);
    if (h == NULL) {
        return;
    }
    h->status = ST_FREE;
    write_footer(h);
    coalesce(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    cell_t *h, *n;
    size_t payload, old;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    h = valid_busy_cell(ptr);
    if (h == NULL) {
        return NULL;
    }

    payload = align_up(new_size);
    if (payload < new_size) {
        return NULL;
    }
    old = h->size;

    /* Shrink (or same size): give the tail back when the remainder
     * can stand alone; otherwise keep the oversized block. */
    if (payload <= old) {
        if (old - payload >= MIN_BLOCK) {
            split_busy(h, block_bytes(payload));
        }
        return ptr;
    }

    /* Grow in place when the right neighbour is free and big enough. */
    n = next_of(h);
    if (n < g_tail && n->status == ST_FREE) {
        size_t need = payload - old;            /* extra payload bytes   */
        size_t ntotal = block_bytes(n->size);   /* neighbour total bytes */

        if (ntotal >= need) {
            if (ntotal - need >= MIN_BLOCK) {
                /* Keep the neighbour's tail as a fresh free block; h
                 * swallows the rest, including the stale header. */
                cell_t *rem = (cell_t *)((char *)n + need);

                rem->size = n->size - need;
                rem->status = ST_FREE;
                write_footer(rem);

                h->size = payload;
                write_footer(h);

                /* The new tail may touch free space on its right. */
                coalesce(rem); /* h is BUSY, so only a right join fires */
            } else {
                /* Absorb the whole neighbour. */
                h->size = old + OVERHEAD + n->size;
                write_footer(h);
            }
            return ptr;
        }
    }

    /* Fallback: allocate elsewhere, copy, release the old block. */
    {
        unsigned char *dst = allocator_malloc(new_size);
        if (dst == NULL) {
            return NULL;
        }
        memcpy(dst, ptr, old);
        allocator_free(ptr);
        return dst;
    }
}
