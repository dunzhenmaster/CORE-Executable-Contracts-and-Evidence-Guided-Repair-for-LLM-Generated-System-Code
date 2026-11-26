#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "allocator.h"

#define ALIGN  ((size_t)sizeof(void *))
#define HEADER ((size_t)sizeof(Block))

/*
 * Boundary-tag block header.  Every block lives inside the caller-provided
 * pool, and the whole pool is covered by a single address-ordered list of
 * these headers.  A free block contains nothing but the header; its payload
 * may be handed out later.
 */
typedef struct Block {
    size_t size;        /* total block bytes, header included */
    size_t req;         /* user-requested size while allocated */
    struct Block *next; /* next physical block in the pool */
    size_t used;        /* 1 = allocated, 0 = free */
} Block;

_Static_assert(sizeof(Block) % sizeof(void *) == 0,
               "block header must preserve pointer alignment");

static Block *g_head;          /* first physical block, or NULL */
static unsigned char *g_start; /* first address managed by allocator */
static unsigned char *g_end;   /* one past the last managed address */

static int is_pow2(size_t x)
{
    return x != 0 && (x & (x - 1)) == 0;
}

/* Round x up to a multiple of a (a is a power of two).  0 on overflow. */
static int align_up(uintptr_t x, size_t a, uintptr_t *out)
{
    uintptr_t mask;

    if (a == 0)
        return 0;
    mask = (uintptr_t)a - 1;
    if (x > UINTPTR_MAX - mask)
        return 0;
    *out = (x + mask) & ~mask;
    return 1;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t base, start, end;

    g_head = NULL;
    g_start = NULL;
    g_end = NULL;

    if (pool == NULL || pool_bytes == 0)
        return;

    base = (uintptr_t)pool;
    if (pool_bytes > (size_t)(UINTPTR_MAX - base))
        return;

    start = (base + (uintptr_t)(ALIGN - 1)) & ~(uintptr_t)(ALIGN - 1);
    end = (base + (uintptr_t)pool_bytes) & ~(uintptr_t)(ALIGN - 1);

    if (end <= start)
        return;
    if ((size_t)(end - start) < HEADER + ALIGN)
        return;

    g_head = (Block *)start;
    g_head->size = (size_t)(end - start);
    g_head->req = 0;
    g_head->next = NULL;
    g_head->used = 0;

    g_start = (unsigned char *)start;
    g_end = (unsigned char *)end;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t rsize, need;
    Block *prev = NULL;
    Block *b = g_head;

    if (g_head == NULL)
        return NULL;
    if (size == 0)
        return NULL;
    if (!is_pow2(alignment))
        return NULL;
    if (alignment % sizeof(void *) != 0)
        return NULL;
    if (size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    rsize = (size + (ALIGN - 1)) & ~(ALIGN - 1);
    if (rsize > SIZE_MAX - HEADER)
        return NULL;
    need = HEADER + rsize;

    while (b != NULL) {
        uintptr_t h0 = (uintptr_t)b;
        uintptr_t bend = h0 + b->size;
        uintptr_t p;
        uintptr_t front;
        uintptr_t a;
        Block *u, *tail, *front_blk;
        Block *oldnext;
        size_t front_sz, rest;
        int ok = 1;

        /* Only free blocks may be carved up.  Skipping live blocks here is
         * what keeps distinct allocations from sharing usable bytes. */
        if (b->used) {
            prev = b;
            b = b->next;
            continue;
        }

        if (!align_up(h0 + HEADER, alignment, &p)) {
            prev = b;
            b = b->next;
            continue;
        }
        front = p - HEADER - h0;

        /* The piece before the aligned pointer must either disappear or be
         * large enough to hold a header of its own. */
        while (front != 0 && front < HEADER) {
            if (p > UINTPTR_MAX - (uintptr_t)alignment) {
                ok = 0;
                break;
            }
            p += (uintptr_t)alignment;
            front += (uintptr_t)alignment;
        }
        if (!ok) {
            prev = b;
            b = b->next;
            continue;
        }

        a = p - HEADER;
        if (a < h0 || a >= bend || need > (uintptr_t)(bend - a)) {
            prev = b;
            b = b->next;
            continue;
        }

        front_sz = (size_t)(a - h0);
        rest = (size_t)(bend - a) - need;
        oldnext = b->next;

        /* Allocated block. */
        u = (Block *)a;
        u->size = need;
        u->req = size;
        u->used = 1;

        /* Trailing free piece, absorbed if too small to stand alone. */
        tail = NULL;
        if (rest >= HEADER) {
            tail = (Block *)(a + need);
            tail->size = rest;
            tail->req = 0;
            tail->used = 0;
            tail->next = oldnext;
            if (tail->next != NULL && tail->next->used == 0) {
                tail->size += tail->next->size;
                tail->next = tail->next->next;
            }
        } else {
            u->size += rest;
        }
        u->next = (tail != NULL) ? tail : oldnext;

        /* Leading free piece (front_sz is 0 or >= HEADER). */
        front_blk = NULL;
        if (front_sz >= HEADER) {
            front_blk = (Block *)h0;
            front_blk->size = front_sz;
            front_blk->req = 0;
            front_blk->used = 0;
            front_blk->next = u;
        }

        if (prev != NULL)
            prev->next = (front_blk != NULL) ? front_blk : u;
        else
            g_head = (front_blk != NULL) ? front_blk : u;

        return (void *)(a + HEADER);
    }

    return NULL;
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(sizeof(void *), size);
}

void allocator_free(void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    Block *b, *prev;
    int found = 0;

    if (ptr == NULL)
        return;
    if (g_start == NULL || p < g_start || p >= g_end)
        return;
    if (((uintptr_t)p & (uintptr_t)(ALIGN - 1)) != 0)
        return;

    b = (Block *)(p - HEADER);
    if ((unsigned char *)b < g_start)
        return;
    if (b->used != 1)
        return;
    if (b->size < HEADER ||
        (uintptr_t)b->size > (uintptr_t)(g_end - (unsigned char *)b))
        return;

    b->used = 0;
    b->req = 0;

    /* Coalesce with the following block. */
    if (b->next != NULL && b->next->used == 0) {
        b->size += b->next->size;
        b->next = b->next->next;
    }

    /* Coalesce with the preceding block. */
    prev = NULL;
    for (Block *x = g_head; x != NULL; x = x->next) {
        if (x == b) {
            found = 1;
            break;
        }
        prev = x;
    }
    if (found && prev != NULL && prev->used == 0) {
        prev->size += b->size;
        prev->next = b->next;
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    unsigned char *p;
    Block *b;
    size_t rsize, need;

    if (ptr == NULL)
        return allocator_malloc(new_size);

    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }

    p = (unsigned char *)ptr;
    if (g_start == NULL || p < g_start || p >= g_end)
        return NULL;
    if (((uintptr_t)p & (uintptr_t)(ALIGN - 1)) != 0)
        return NULL;
    b = (Block *)(p - HEADER);
    if ((unsigned char *)b < g_start || b->used != 1)
        return NULL;

    if (new_size > SIZE_MAX - (ALIGN - 1))
        return NULL;
    rsize = (new_size + (ALIGN - 1)) & ~(ALIGN - 1);
    if (rsize > SIZE_MAX - HEADER)
        return NULL;
    need = HEADER + rsize;

    /* Shrink (or keep) in place. */
    if (b->size >= need) {
        size_t rest = b->size - need;

        if (rest >= HEADER + ALIGN) {
            Block *tail = (Block *)((unsigned char *)b + need);

            tail->size = rest;
            tail->req = 0;
            tail->used = 0;
            tail->next = b->next;
            b->size = need;
            b->next = tail;
            if (tail->next != NULL && tail->next->used == 0) {
                tail->size += tail->next->size;
                tail->next = tail->next->next;
            }
        }
        b->req = new_size;
        return ptr;
    }

    /* Grow in place by absorbing the adjacent free block, if any. */
    if (b->next != NULL && b->next->used == 0 &&
        b->size + b->next->size >= need) {
        Block *nxt = b->next;
        size_t rest;

        b->size += nxt->size;
        b->next = nxt->next;
        rest = b->size - need;
        if (rest >= HEADER + ALIGN) {
            Block *tail = (Block *)((unsigned char *)b + need);

            tail->size = rest;
            tail->req = 0;
            tail->used = 0;
            tail->next = b->next;
            b->size = need;
            b->next = tail;
            if (tail->next != NULL && tail->next->used == 0) {
                tail->size += tail->next->size;
                tail->next = tail->next->next;
            }
        }
        b->req = new_size;
        return ptr;
    }

    /* Otherwise move to a fresh block.  Failure leaves the original intact. */
    {
        void *np = allocator_malloc(new_size);
        size_t copy;

        if (np == NULL)
            return NULL;
        copy = (b->req < new_size) ? b->req : new_size;
        if (copy > 0)
            memcpy(np, ptr, copy);
        allocator_free(ptr);
        return np;
    }
}
