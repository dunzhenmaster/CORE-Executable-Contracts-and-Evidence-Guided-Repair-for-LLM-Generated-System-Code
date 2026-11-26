#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Pool-internal allocator.
 *
 * The pool is carved into blocks laid out linearly, each preceded by a
 * block_hdr.  Headers are chained in address order (single linked list).
 * Free blocks are kept inside the same chain and located by first fit;
 * freeing marks a block free and coalesces it with any free neighbours.
 *
 * Every header and payload starts at a 16-byte boundary, so ordinary
 * allocations are already 16-byte aligned.  Stronger alignment requests
 * are satisfied by over-allocating one raw block and returning an aligned
 * address inside its payload; the raw block header address is saved in the
 * pointer slot immediately before the returned address so allocator_free
 * can find the block again.
 */

#define HDR_MAGIC    ((uintptr_t)0xA110C87ED1234567ULL)
#define ALIGNMENT    ((size_t)16)
#define MIN_PAYLOAD  ((size_t)16)

typedef struct block_hdr {
    uintptr_t magic;
    size_t size;                 /* payload bytes, excluding the header */
    int is_aligned;              /* payload handed out via aligned_alloc */
    int free;                    /* non-zero when the block is free */
    struct block_hdr *next;      /* next block in linear pool order */
} block_hdr;

#define HDR_SIZE ((sizeof(block_hdr) + (ALIGNMENT - 1)) & ~(ALIGNMENT - 1))

static unsigned char *g_pool_base;
static unsigned char *g_pool_end;
static block_hdr *g_head;

static size_t round_up(size_t v, size_t a) {
    return (v + (a - 1)) & ~(a - 1);
}

static int in_pool(const void *p) {
    return (const unsigned char *)p >= g_pool_base &&
           (const unsigned char *)p < g_pool_end;
}

void allocator_init(void *pool, size_t pool_bytes) {
    unsigned char *base = (unsigned char *)pool;
    uintptr_t aligned =
        ((uintptr_t)base + (ALIGNMENT - 1)) & ~((uintptr_t)ALIGNMENT - 1);

    g_pool_base = base;
    g_pool_end = base + pool_bytes;
    g_head = NULL;

    if (pool == NULL || (size_t)(g_pool_end - (unsigned char *)aligned) <
                            HDR_SIZE + MIN_PAYLOAD) {
        return;
    }

    block_hdr *h = (block_hdr *)aligned;
    h->magic = HDR_MAGIC;
    h->size = (size_t)(g_pool_end - (unsigned char *)h) - HDR_SIZE;
    h->size &= ~(ALIGNMENT - 1);
    h->is_aligned = 0;
    h->free = 1;
    h->next = NULL;
    g_head = h;
}

/* Split a free block if the trailing remainder can hold its own block. */
static void maybe_split(block_hdr *h, size_t wanted) {
    if (h->size >= wanted + HDR_SIZE + MIN_PAYLOAD) {
        block_hdr *tail =
            (block_hdr *)((unsigned char *)h + HDR_SIZE + wanted);
        tail->magic = HDR_MAGIC;
        tail->size = h->size - wanted - HDR_SIZE;
        tail->is_aligned = 0;
        tail->free = 1;
        tail->next = h->next;
        h->size = wanted;
        h->next = tail;
    }
}

static void *block_payload(block_hdr *h) {
    return (unsigned char *)h + HDR_SIZE;
}

void *allocator_malloc(size_t size) {
    if (g_head == NULL) {
        return NULL;
    }
    if (size == 0) {
        size = MIN_PAYLOAD;
    }
    size_t wanted = round_up(size, ALIGNMENT);

    for (block_hdr *h = g_head; h != NULL; h = h->next) {
        if (h->free && h->size >= wanted) {
            maybe_split(h, wanted);
            h->free = 0;
            return block_payload(h);
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL; /* alignment must be a power of two */
    }
    if (size == 0) {
        size = MIN_PAYLOAD;
    }
    size_t wanted = round_up(size, ALIGNMENT);

    /* Normal payloads are already 16-byte aligned. */
    if (alignment <= ALIGNMENT) {
        return allocator_malloc(wanted);
    }

    /* Extra room for shifting to the aligned address plus a back pointer. */
    size_t raw_wanted = wanted + alignment + ALIGNMENT;
    block_hdr *h = NULL;
    for (block_hdr *cur = g_head; cur != NULL; cur = cur->next) {
        if (cur->free && cur->size >= raw_wanted) {
            h = cur;
            break;
        }
    }
    if (h == NULL) {
        return NULL;
    }

    maybe_split(h, raw_wanted);
    h->free = 0;
    h->is_aligned = 1;

    unsigned char *raw = block_payload(h);
    uintptr_t addr =
        ((uintptr_t)raw + ALIGNMENT + alignment - 1) & ~((uintptr_t)alignment - 1);
    unsigned char *aligned_ptr = (unsigned char *)addr;

    /* The slot before the returned address remembers the raw block header. */
    ((block_hdr **)aligned_ptr)[-1] = h;
    return aligned_ptr;
}

/* Merge every adjacent pair of free blocks in the linear chain. */
static void coalesce(void) {
    for (block_hdr *h = g_head; h != NULL; h = h->next) {
        while (h->free && h->next != NULL && h->next->free) {
            block_hdr *tail = h->next;
            h->size += HDR_SIZE + tail->size;
            h->next = tail->next;
            tail->magic = 0;
        }
    }
}

/* Resolve a user pointer to the backing block header. */
static block_hdr *resolve_block(void *ptr) {
    if (ptr == NULL || !in_pool(ptr)) {
        return NULL;
    }

    block_hdr *direct = (block_hdr *)((unsigned char *)ptr - HDR_SIZE);
    if (in_pool(direct) && direct->magic == HDR_MAGIC &&
        !direct->is_aligned && block_payload(direct) == ptr) {
        return direct;
    }

    block_hdr *backing = ((block_hdr **)ptr)[-1];
    if (in_pool(backing) && backing->magic == HDR_MAGIC &&
        backing->is_aligned) {
        return backing;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    block_hdr *h = resolve_block(ptr);
    if (h == NULL || h->free) {
        return;
    }
    h->free = 1;
    h->is_aligned = 0;
    coalesce();
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    block_hdr *h = resolve_block(ptr);
    if (h == NULL) {
        return NULL;
    }

    size_t wanted = round_up(new_size, ALIGNMENT);
    int aligned_backed = (block_payload(h) != ptr);
    size_t usable = (size_t)((unsigned char *)block_payload(h) + h->size -
                             (unsigned char *)ptr);

    /* Already big enough: keep the block (and its contents). */
    if ((aligned_backed ? usable : h->size) >= wanted) {
        if (!aligned_backed) {
            maybe_split(h, wanted);
        }
        return ptr;
    }

    /* Try to absorb the following block when it is free. */
    if (!aligned_backed && h->next != NULL && h->next->free) {
        block_hdr *nxt = h->next;
        size_t combined = h->size + HDR_SIZE + nxt->size;
        if (combined >= wanted) {
            h->size = combined;
            h->next = nxt->next;
            nxt->magic = 0;
            maybe_split(h, wanted);
            return ptr;
        }
    }

    /* Otherwise move the data into a fresh block. */
    void *fresh = allocator_malloc(wanted);
    if (fresh == NULL) {
        return NULL;
    }
    /* Bytes reachable from the user pointer (aligned ptrs sit inside the
     * raw payload, so this can be less than h->size). */
    size_t copy_bytes = usable < new_size ? usable : new_size;
    memcpy(fresh, ptr, copy_bytes);
    allocator_free(ptr);
    return fresh;
}
