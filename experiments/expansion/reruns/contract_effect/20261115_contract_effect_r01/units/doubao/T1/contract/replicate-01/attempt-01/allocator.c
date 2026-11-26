#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into a doubly linked list of blocks.  Each block starts
 * with a header (block_t) followed by its usable payload.  Free blocks are
 * kept in the same list; allocation uses first fit and splits blocks, while
 * free() marks a block free and coalesces it with free neighbours.
 *
 * All bookkeeping lives either in the pool itself (block headers) or in the
 * fixed-size static variables below.  No system allocator, threads, signals,
 * atomics or file system access are used.
 */

#define BLOCK_MAGIC 0xA110CA7Eu

#define FLAG_FREE    1u
#define FLAG_ALIGNED 2u

/* Natural alignment of every block header and every regular payload. */
#define HDR_ALIGN ((size_t)_Alignof(max_align_t))

/* Minimum payload worth keeping as a separate split block. */
#define MIN_PAYLOAD HDR_ALIGN

typedef struct block_header block_t;
struct block_header {
    uint32_t magic;
    uint32_t flags;
    size_t   size;        /* usable payload bytes belonging to this block */
    block_t *next;
    block_t *prev;
    void    *aligned_ptr; /* user pointer for aligned blocks, else NULL */
};

/* Header slot size, rounded up so consecutive headers stay aligned. */
#define HEADER_SIZE ((((size_t)sizeof(block_t) + HDR_ALIGN - 1u) / HDR_ALIGN) * HDR_ALIGN)

static unsigned char *g_pool_end;
static block_t       *g_head;

static inline uintptr_t align_up_uint(uintptr_t x, size_t a) {
    return (x + (uintptr_t)(a - 1u)) & ~((uintptr_t)a - 1u);
}

static inline size_t align_up_size(size_t x, size_t a) {
    return (size_t)align_up_uint((uintptr_t)x, a);
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool_end = NULL;
    g_head = NULL;

    if (pool == NULL || pool_bytes < HEADER_SIZE + MIN_PAYLOAD) {
        return;
    }

    unsigned char *base = (unsigned char *)pool;
    g_pool_end = base + pool_bytes;

    uintptr_t start = align_up_uint((uintptr_t)base, HDR_ALIGN);
    uintptr_t end = (uintptr_t)g_pool_end & ~((uintptr_t)HDR_ALIGN - 1u);
    if (end <= start + HEADER_SIZE) {
        g_pool_end = NULL;
        return;
    }

    block_t *b = (block_t *)start;
    b->magic = BLOCK_MAGIC;
    b->flags = FLAG_FREE;
    b->size = (size_t)(end - start) - HEADER_SIZE;
    b->next = NULL;
    b->prev = NULL;
    b->aligned_ptr = NULL;
    g_head = b;
}

/* Find the block whose regular (right-after-header) payload equals ptr. */
static block_t *find_regular_block(void *ptr) {
    for (block_t *b = g_head; b != NULL; b = b->next) {
        if ((void *)((unsigned char *)b + HEADER_SIZE) == ptr) {
            return b;
        }
    }
    return NULL;
}

/* Resolve an aligned-allocation user pointer via its back pointer. */
static block_t *find_aligned_block(void *ptr) {
    block_t *cand = *(block_t **)((unsigned char *)ptr - sizeof(void *));
    if (cand == NULL) {
        return NULL;
    }
    if (cand->magic != BLOCK_MAGIC) {
        return NULL;
    }
    if ((cand->flags & FLAG_ALIGNED) == 0u) {
        return NULL;
    }
    if (cand->aligned_ptr != ptr) {
        return NULL;
    }
    return cand;
}

void *allocator_malloc(size_t size) {
    if (size == 0u) {
        return NULL;
    }
    if (size > SIZE_MAX - HDR_ALIGN) {
        return NULL;
    }

    size_t need = align_up_size(size, HDR_ALIGN);

    for (block_t *b = g_head; b != NULL; b = b->next) {
        if ((b->flags & FLAG_FREE) == 0u || b->size < need) {
            continue;
        }

        /* Carve a trailing free block when the remainder is usable. */
        if (b->size - need >= HEADER_SIZE + MIN_PAYLOAD) {
            block_t *nb =
                (block_t *)((unsigned char *)b + HEADER_SIZE + need);
            nb->magic = BLOCK_MAGIC;
            nb->flags = FLAG_FREE;
            nb->size = b->size - need - HEADER_SIZE;
            nb->prev = b;
            nb->next = b->next;
            nb->aligned_ptr = NULL;
            if (b->next != NULL) {
                b->next->prev = nb;
            }
            b->next = nb;
            b->size = need;
        }

        b->flags &= ~FLAG_FREE;
        b->aligned_ptr = NULL;
        return (unsigned char *)b + HEADER_SIZE;
    }

    return NULL; /* unsatisfied: nothing was modified */
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (size == 0u) {
        return NULL;
    }
    /* alignment must be a power of two and a multiple of sizeof(void *). */
    if (alignment < sizeof(void *) || (alignment & (alignment - 1u)) != 0u) {
        return NULL;
    }
    if ((alignment % sizeof(void *)) != 0u) {
        return NULL;
    }

    /*
     * Reserve room for a back pointer just before the user pointer plus the
     * worst-case alignment slack.
     */
    size_t slack = sizeof(void *) + alignment - 1u;
    if (size > SIZE_MAX - slack - HEADER_SIZE) {
        return NULL;
    }
    size_t need = size + slack;

    for (block_t *b = g_head; b != NULL; b = b->next) {
        if ((b->flags & FLAG_FREE) == 0u || b->size < need) {
            continue;
        }

        unsigned char *payload = (unsigned char *)b + HEADER_SIZE;
        unsigned char *p = (unsigned char *)align_up_uint(
            (uintptr_t)(payload + sizeof(void *)), alignment);

        /* Guaranteed by the need/slack arithmetic above. */
        if ((size_t)((p + size) - payload) > b->size) {
            continue;
        }

        *(block_t **)(p - sizeof(void *)) = b;
        b->aligned_ptr = p;
        b->flags = (b->flags & ~FLAG_FREE) | FLAG_ALIGNED;

        /* Split the aligned tail remainder when worthwhile. */
        size_t used = align_up_size((size_t)((p + size) - payload), HDR_ALIGN);
        if (used < b->size && (b->size - used) >= HEADER_SIZE + MIN_PAYLOAD) {
            block_t *nb = (block_t *)(payload + used);
            nb->magic = BLOCK_MAGIC;
            nb->flags = FLAG_FREE;
            nb->size = b->size - used - HEADER_SIZE;
            nb->prev = b;
            nb->next = b->next;
            nb->aligned_ptr = NULL;
            if (b->next != NULL) {
                b->next->prev = nb;
            }
            b->next = nb;
            b->size = used;
        }

        return p;
    }

    return NULL; /* unsatisfied: nothing was modified */
}

void allocator_free(void *ptr) {
    if (ptr == NULL) {
        return; /* contract: free(NULL) is a no-op */
    }

    block_t *b = find_regular_block(ptr);
    if (b == NULL) {
        b = find_aligned_block(ptr);
    }
    if (b == NULL || b->magic != BLOCK_MAGIC) {
        return; /* not a pointer this allocator handed out */
    }

    b->flags |= FLAG_FREE;
    b->aligned_ptr = NULL;

    /* Coalesce with the next block when it is free. */
    if (b->next != NULL && (b->next->flags & FLAG_FREE) != 0u) {
        block_t *n = b->next;
        b->size += HEADER_SIZE + n->size;
        b->next = n->next;
        if (n->next != NULL) {
            n->next->prev = b;
        }
        n->magic = 0u;
    }

    /* Coalesce with the previous block when it is free. */
    if (b->prev != NULL && (b->prev->flags & FLAG_FREE) != 0u) {
        block_t *p = b->prev;
        p->size += HEADER_SIZE + b->size;
        p->next = b->next;
        if (b->next != NULL) {
            b->next->prev = p;
        }
        b->magic = 0u;
    }
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }

    block_t *b = find_regular_block(ptr);
    int is_aligned = 0;
    if (b == NULL) {
        b = find_aligned_block(ptr);
        is_aligned = (b != NULL);
    }
    if (b == NULL || b->magic != BLOCK_MAGIC) {
        return NULL;
    }

    unsigned char *payload = (unsigned char *)b + HEADER_SIZE;
    size_t old_usable = is_aligned
                            ? (size_t)((payload + b->size) - (unsigned char *)ptr)
                            : b->size;

    /* The existing block already holds the request: keep it in place. */
    if (old_usable >= new_size) {
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (np == NULL) {
        return NULL; /* contract: original block stays unchanged */
    }

    memcpy(np, ptr, old_usable);
    allocator_free(ptr);
    return np;
}
