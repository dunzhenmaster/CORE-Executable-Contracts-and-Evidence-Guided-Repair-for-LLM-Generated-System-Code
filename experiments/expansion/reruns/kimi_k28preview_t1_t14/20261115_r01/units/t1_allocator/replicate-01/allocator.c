#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Allocator design
 * ----------------
 * The pool is carved into blocks of the form:
 *
 *   [ block header (32 bytes) | payload ... | footer (8 bytes) ]
 *
 * Every block has a 32-byte header (so returned pointers are >= 16-byte
 * aligned) and an 8-byte footer holding the block's total size with the
 * low bit set as the "in use" flag.  Free blocks carry their footer too,
 * so both the previous and next physical blocks' state can be determined
 * in O(1) by looking at adjacent footers/headers.
 *
 * Free blocks are kept in an address-ordered doubly linked list (fd/bk
 * pointers stored in the free block's payload).  Allocation uses first
 * fit; freeing coalesces eagerly with both neighbors.
 *
 * Over-aligned allocations (alignment > 16) are served from a normal
 * block that has enough leading slack.  A small secondary header is
 * placed just before the user pointer so allocator_free / realloc can
 * recover the real block base.
 */

#define ALIGNMENT     ((size_t)16)
#define HDR_BYTES     ((size_t)32)
#define FTR_BYTES     ((size_t)8)
#define MIN_BLOCK     (HDR_BYTES + FTR_BYTES + ALIGNMENT)

#define FLAG_FREE     ((size_t)0)
#define FLAG_USED     ((size_t)1)

#define ALIGNED_MAGIC ((size_t)0xA11CED00u)

typedef struct block block;
struct block {
    size_t size_flags; /* total block bytes (hdr+payload+footer) | flag */
    size_t _pad0;
    block *fd;         /* free list links (payload area when free) */
    block *bk;
    size_t _pad1;
};

typedef struct {
    size_t magic;      /* ALIGNED_MAGIC */
    void  *base;       /* block to free */
    size_t size;       /* requested payload size */
    size_t _pad;
} aligned_hdr;

static unsigned char *g_pool;
static size_t g_pool_bytes;
static block *g_first;     /* lowest-address block */
static block *g_free_head; /* address-ordered free list */

static size_t align_up(size_t v, size_t a) {
    return (v + (a - 1)) & ~(a - 1);
}

static size_t blk_size(const block *b) {
    return b->size_flags & ~(size_t)FLAG_USED;
}

static int blk_used(const block *b) {
    return (int)(b->size_flags & FLAG_USED);
}

/* The footer of a block sits just past its payload. */
static size_t *blk_footer(block *b) {
    return (size_t *)((unsigned char *)b + blk_size(b) - FTR_BYTES);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool = (unsigned char *)pool;
    g_pool_bytes = pool_bytes;
    g_first = 0;
    g_free_head = 0;

    if (!pool || pool_bytes < MIN_BLOCK) {
        return;
    }

    /* Align the start of the first block to 16 bytes. */
    uintptr_t start = (uintptr_t)pool;
    uintptr_t first = (start + (ALIGNMENT - 1)) & ~(uintptr_t)(ALIGNMENT - 1);
    size_t lead = (size_t)(first - start);
    if (pool_bytes - lead < MIN_BLOCK) {
        return;
    }

    size_t total = (pool_bytes - lead) & ~(ALIGNMENT - 1);
    if (total < MIN_BLOCK) {
        return;
    }

    block *b = (block *)first;
    b->size_flags = total | FLAG_FREE;
    *blk_footer(b) = b->size_flags;

    b->fd = 0;
    b->bk = 0;
    g_first = b;
    g_free_head = b;
}

static void free_list_insert(block *b) {
    /* Address-ordered insertion: walk to the right spot. */
    block *cur = g_free_head;
    block *prev = 0;
    while (cur && cur < b) {
        prev = cur;
        cur = cur->fd;
    }
    b->fd = cur;
    b->bk = prev;
    if (cur) {
        cur->bk = b;
    }
    if (prev) {
        prev->fd = b;
    } else {
        g_free_head = b;
    }
}

static void free_list_remove(block *b) {
    if (b->bk) {
        b->bk->fd = b->fd;
    } else {
        g_free_head = b->fd;
    }
    if (b->fd) {
        b->fd->bk = b->bk;
    }
    b->fd = 0;
    b->bk = 0;
}

static void mark_used(block *b) {
    b->size_flags = (b->size_flags & ~(size_t)FLAG_USED) | FLAG_USED;
    *blk_footer(b) = b->size_flags;
}

static void mark_free(block *b) {
    b->size_flags = (b->size_flags & ~(size_t)FLAG_USED) | FLAG_FREE;
    *blk_footer(b) = b->size_flags;
}

static void split_block(block *b, size_t want_total) {
    size_t rem = blk_size(b) - want_total;
    if (rem >= MIN_BLOCK) {
        block *t = (block *)((unsigned char *)b + want_total);
        t->size_flags = rem | FLAG_FREE;
        *blk_footer(t) = t->size_flags;

        t->fd = 0;
        t->bk = 0;
        free_list_insert(t);

        mark_used(b);
        b->size_flags = want_total | FLAG_USED;
        *blk_footer(b) = b->size_flags;
    } else {
        mark_used(b);
    }
}

static void *alloc_from_pool(size_t payload) {
    if (!g_first || payload == 0) {
        return 0;
    }
    size_t want = align_up(payload, ALIGNMENT);
    size_t want_total = HDR_BYTES + want + FTR_BYTES;
    for (block *b = g_free_head; b; b = b->fd) {
        if (blk_size(b) >= want_total) {
            free_list_remove(b);
            split_block(b, want_total);
            return (void *)((unsigned char *)b + HDR_BYTES);
        }
    }
    return 0;
}

void *allocator_malloc(size_t size) {
    if (size == 0) {
        return 0;
    }
    return alloc_from_pool(size);
}

static int is_power_of_two(size_t v) {
    return v && !(v & (v - 1));
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0 || !is_power_of_two(alignment) || alignment < sizeof(void *)) {
        return 0;
    }
    if (alignment <= ALIGNMENT) {
        return alloc_from_pool(size);
    }

    /* Need room for payload + secondary header + alignment slack. */
    size_t want = align_up(size, ALIGNMENT);
    size_t total = want + alignment + sizeof(aligned_hdr) + HDR_BYTES + FTR_BYTES;
    void *base = alloc_from_pool(total);
    if (!base) {
        return 0;
    }

    uintptr_t p = (uintptr_t)base + sizeof(aligned_hdr);
    uintptr_t user = (p + (alignment - 1)) & ~(uintptr_t)(alignment - 1);
    aligned_hdr *ah = (aligned_hdr *)(user - sizeof(aligned_hdr));
    ah->magic = ALIGNED_MAGIC;
    ah->base = base;
    ah->size = size;
    ah->_pad = 0;
    return (void *)user;
}

void allocator_free(void *ptr) {
    if (!ptr) {
        return;
    }
    unsigned char *p = (unsigned char *)ptr;
    if (p < g_pool + HDR_BYTES || p >= g_pool + g_pool_bytes) {
        return;
    }

    aligned_hdr *ah = (aligned_hdr *)(p - sizeof(aligned_hdr));
    if (ah->magic == ALIGNED_MAGIC) {
        allocator_free(ah->base);
        return;
    }

    block *b = (block *)(p - HDR_BYTES);
    size_t total = blk_size(b);
    if (total < MIN_BLOCK || (unsigned char *)b + total > g_pool + g_pool_bytes) {
        return;
    }

    mark_free(b);

    /* Coalesce with the previous physical block (if free). */
    if ((unsigned char *)b > g_pool + ALIGNMENT) {
        size_t prev_footer = *(size_t *)((unsigned char *)b - FTR_BYTES);
        if (!(prev_footer & FLAG_USED)) {
            size_t prev_total = prev_footer & ~(size_t)FLAG_USED;
            block *prev = (block *)((unsigned char *)b - prev_total);
            if ((unsigned char *)prev >= g_pool + ALIGNMENT &&
                blk_size(prev) == prev_total && !blk_used(prev)) {
                free_list_remove(prev);
                prev->size_flags = (prev_total + total) | FLAG_FREE;
                *blk_footer(prev) = prev->size_flags;
                b = prev;
                total = prev_total + total;
            }
        }
    }

    /* Coalesce with the next physical block (if free). */
    unsigned char *next_addr = (unsigned char *)b + total;
    if (next_addr + MIN_BLOCK <= g_pool + g_pool_bytes) {
        block *next = (block *)next_addr;
        size_t next_total = blk_size(next);
        if (next_total >= MIN_BLOCK &&
            (unsigned char *)next + next_total <= g_pool + g_pool_bytes &&
            !blk_used(next)) {
            free_list_remove(next);
            total += next_total;
            b->size_flags = total | FLAG_FREE;
            *blk_footer(b) = b->size_flags;
        }
    }

    free_list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return 0;
    }

    unsigned char *p = (unsigned char *)ptr;
    void *base = ptr;
    size_t old_payload = 0;

    aligned_hdr *ah = (aligned_hdr *)(p - sizeof(aligned_hdr));
    if (ah->magic == ALIGNED_MAGIC && p >= g_pool && p < g_pool + g_pool_bytes) {
        old_payload = ah->size;
        base = ah->base;
    } else {
        block *b = (block *)(p - HDR_BYTES);
        size_t total = blk_size(b);
        if (total < MIN_BLOCK || (unsigned char *)b + total > g_pool + g_pool_bytes) {
            return 0;
        }
        old_payload = total - HDR_BYTES - FTR_BYTES;
    }

    /* In-place shrink: keep the block if we would save little. */
    size_t want = align_up(new_size, ALIGNMENT);
    if (want <= old_payload && old_payload - want < MIN_BLOCK) {
        return ptr;
    }

    void *n = allocator_malloc(new_size);
    if (!n) {
        return 0;
    }
    memcpy(n, ptr, old_payload < new_size ? old_payload : new_size);
    allocator_free(base);
    return n;
}
