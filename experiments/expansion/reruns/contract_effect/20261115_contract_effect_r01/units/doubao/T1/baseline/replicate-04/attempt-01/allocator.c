#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Self-contained allocator over a fixed, caller-provided pool.
 *
 * Design: implicit free list with boundary tags (header + footer on
 * every block).  Each block is 16-byte aligned.  The 8-byte header and
 * footer both store (block_size | alloc_flag); because sizes are
 * multiples of 16 the low bits are free for flags.  Blocks live
 * contiguously between an always-allocated prologue block and a
 * zero-size epilogue header, so both neighbours are reachable in O(1)
 * and free blocks are coalesced in both directions immediately.
 *
 * All bookkeeping lives either inside the pool itself or in the fixed
 * static tables below.  No system allocator, threads, signals, atomics
 * or filesystem access are used.
 */

#define ALIGNMENT          16u
#define WORD_SIZE          8u
#define HDR_SIZE           16u   /* 16-byte header keeps payload 16-aligned */
#define FTR_SIZE           WORD_SIZE
#define OVERHEAD           (HDR_SIZE + FTR_SIZE)          /* 24 bytes */
#define MIN_BLOCK_SIZE     32u   /* hdr 16 + payload 8 + ftr 8 */
#define ALLOC_FLAG         ((size_t)1)
#define SIZE_BITS_MASK     (~(size_t)0x7)
#define ALIGN_UP(x)        (((x) + (ALIGNMENT - 1u)) & ~(size_t)(ALIGNMENT - 1u))

/*
 * Requests with alignment greater than the natural 16-byte alignment
 * are served by over-allocating and returning an offset pointer.  The
 * mapping back to the real block is kept in this fixed table.
 */
#define ALIGNED_TABLE_ENTRIES 1024

static unsigned char *s_pool_base;
static size_t         s_pool_size;
static unsigned char *s_prologue;   /* first block, always allocated */
static int            s_ready;

static void *s_aligned_user[ALIGNED_TABLE_ENTRIES];
static void *s_aligned_real[ALIGNED_TABLE_ENTRIES];

/* ---- word access (memcpy keeps this alias-safe and gcc lowers it to loads/stores) */

static size_t get_word(const unsigned char *p) {
    size_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static void put_word(unsigned char *p, size_t v) {
    memcpy(p, &v, sizeof(v));
}

/* ---- block helpers */

static size_t block_size(const unsigned char *bp) {
    return get_word(bp) & SIZE_BITS_MASK;
}

static int block_allocated(const unsigned char *bp) {
    return (int)(get_word(bp) & ALLOC_FLAG);
}

static void set_block(unsigned char *bp, size_t size, int allocated) {
    size_t v = size | (allocated ? ALLOC_FLAG : 0u);
    put_word(bp, v);                                  /* header */
    put_word(bp + size - FTR_SIZE, v);                /* footer */
}

static unsigned char *next_block(unsigned char *bp) {
    return bp + block_size(bp);
}

static unsigned char *prev_block(unsigned char *bp) {
    size_t previous_size = get_word(bp - FTR_SIZE) & SIZE_BITS_MASK;
    return bp - previous_size;
}

static unsigned char *payload_to_block(void *ptr) {
    return (unsigned char *)ptr - HDR_SIZE;
}

static void *block_to_payload(unsigned char *bp) {
    return bp + HDR_SIZE;
}

/* ---- over-aligned allocation table */

static int table_find_slot(void) {
    for (int i = 0; i < ALIGNED_TABLE_ENTRIES; ++i) {
        if (s_aligned_user[i] == NULL) {
            return i;
        }
    }
    return -1;
}

static int table_find(void *user_ptr) {
    for (int i = 0; i < ALIGNED_TABLE_ENTRIES; ++i) {
        if (s_aligned_user[i] == user_ptr) {
            return i;
        }
    }
    return -1;
}

static void table_clear(int slot) {
    s_aligned_user[slot] = NULL;
    s_aligned_real[slot] = NULL;
}

/* ---- pool initialisation */

void allocator_init(void *pool, size_t pool_bytes) {
    for (int i = 0; i < ALIGNED_TABLE_ENTRIES; ++i) {
        s_aligned_user[i] = NULL;
        s_aligned_real[i] = NULL;
    }
    s_ready = 0;
    s_prologue = NULL;
    s_pool_base = (unsigned char *)pool;
    s_pool_size = pool_bytes;

    if (pool == NULL || pool_bytes < 64u) {
        return;
    }

    uintptr_t begin =
        ((uintptr_t)pool + (ALIGNMENT - 1u)) & ~(uintptr_t)(ALIGNMENT - 1u);
    uintptr_t end =
        ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(ALIGNMENT - 1u);
    if (end <= begin || (size_t)(end - begin) < 64u) {
        return;
    }

    size_t span = (size_t)(end - begin);             /* multiple of 16 */
    unsigned char *heap = (unsigned char *)begin;

    /* Prologue: 16-byte block, permanently allocated. */
    s_prologue = heap;
    set_block(heap, 16u, 1);

    /* One large free block covering everything except the epilogue. */
    size_t free_size = span - 16u - 16u;
    set_block(heap + 16u, free_size, 0);

    /* Epilogue: allocated header with size 0 (plus 8 bytes padding). */
    put_word(heap + span - 16u, ALLOC_FLAG);

    s_ready = 1;
}

/* ---- first-fit search and placement */

static unsigned char *find_fit(size_t need) {
    unsigned char *bp = next_block(s_prologue);
    while (block_size(bp) != 0u) {
        if (!block_allocated(bp) && block_size(bp) >= need) {
            return bp;
        }
        bp = next_block(bp);
    }
    return NULL;
}

static void place_block(unsigned char *bp, size_t need) {
    size_t old_size = block_size(bp);
    if (old_size - need >= MIN_BLOCK_SIZE) {
        set_block(bp, need, 1);
        set_block(bp + need, old_size - need, 0);   /* split remainder */
    } else {
        set_block(bp, old_size, 1);                 /* keep the whole block */
    }
}

/* ---- public API */

void *allocator_malloc(size_t size) {
    if (!s_ready) {
        return NULL;
    }
    if (size == 0u) {
        size = 1u;
    }
    if (size > SIZE_MAX - OVERHEAD - ALIGNMENT) {
        return NULL;
    }

    size_t need = ALIGN_UP(size + OVERHEAD);
    if (need < MIN_BLOCK_SIZE) {
        need = MIN_BLOCK_SIZE;
    }

    unsigned char *bp = find_fit(need);
    if (bp == NULL) {
        return NULL;
    }
    place_block(bp, need);
    return block_to_payload(bp);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!s_ready) {
        return NULL;
    }
    /* Alignment must be a power of two. */
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return NULL;
    }
    if (size == 0u) {
        size = 1u;
    }
    /* Natural payload alignment already satisfies every smaller request. */
    if (alignment <= ALIGNMENT) {
        return allocator_malloc(size);
    }
    if (size > SIZE_MAX - alignment - 64u) {
        return NULL;
    }

    int slot = table_find_slot();
    if (slot < 0) {
        return NULL;
    }

    /*
     * Over-allocate enough that an aligned address exists inside the
     * payload with room for one saved pointer in front of it.
     */
    size_t capacity = size + alignment + sizeof(void *) + ALIGNMENT;
    void *real = allocator_malloc(capacity);
    if (real == NULL) {
        return NULL;
    }

    uintptr_t aligned_addr =
        ((uintptr_t)real + sizeof(void *) + (alignment - 1u))
        & ~((uintptr_t)alignment - 1u);

    ((void **)aligned_addr)[-1] = real;   /* remember the real block */
    s_aligned_user[slot] = (void *)aligned_addr;
    s_aligned_real[slot] = real;
    return (void *)aligned_addr;
}

static unsigned char *coalesce(unsigned char *bp) {
    unsigned char *nb = next_block(bp);
    unsigned char *pb = prev_block(bp);
    size_t size = block_size(bp);

    if (!block_allocated(nb)) {
        size += block_size(nb);
    }
    if (!block_allocated(pb)) {
        size += block_size(pb);
        bp = pb;
    }
    set_block(bp, size, 0);
    return bp;
}

void allocator_free(void *ptr) {
    if (ptr == NULL || !s_ready) {
        return;
    }

    /* Resolve over-aligned allocations back to their real block. */
    int slot = table_find(ptr);
    if (slot >= 0) {
        ptr = s_aligned_real[slot];
        table_clear(slot);
    }

    unsigned char *bp = payload_to_block(ptr);
    if (bp < s_pool_base || bp >= s_pool_base + s_pool_size) {
        return;
    }

    set_block(bp, block_size(bp), 0);
    coalesce(bp);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (!s_ready) {
        return NULL;
    }
    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size > SIZE_MAX - OVERHEAD - ALIGNMENT) {
        return NULL;
    }

    int slot = table_find(ptr);
    void *real = (slot >= 0) ? s_aligned_real[slot] : ptr;
    unsigned char *bp = payload_to_block(real);
    if (bp < s_pool_base || bp >= s_pool_base + s_pool_size) {
        return NULL;
    }

    size_t old_payload = block_size(bp) - OVERHEAD;
    size_t need = ALIGN_UP(new_size + OVERHEAD);
    if (need < MIN_BLOCK_SIZE) {
        need = MIN_BLOCK_SIZE;
    }

    /* Case 1: the current block is already large enough (maybe split). */
    if (need <= block_size(bp)) {
        size_t old_size = block_size(bp);
        if (old_size - need >= MIN_BLOCK_SIZE) {
            set_block(bp, need, 1);
            set_block(bp + need, old_size - need, 0);
        }
        return ptr;
    }

    /* Case 2: grow in place by absorbing a free successor block. */
    unsigned char *nb = next_block(bp);
    if (!block_allocated(nb)) {
        size_t combined = block_size(bp) + block_size(nb);
        if (combined >= need) {
            set_block(bp, combined, 1);
            place_block(bp, need);
            return ptr;
        }
    }

    /* Case 3: relocate to a new block and preserve the contents. */
    void *moved = allocator_malloc(new_size);
    if (moved == NULL) {
        return NULL;
    }
    size_t copy_bytes = (old_payload < new_size) ? old_payload : new_size;
    memcpy(moved, real, copy_bytes);

    if (slot >= 0) {
        table_clear(slot);
    }
    allocator_free(real);
    return moved;
}
