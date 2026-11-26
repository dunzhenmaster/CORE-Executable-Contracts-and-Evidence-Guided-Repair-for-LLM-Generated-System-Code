#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Fixed-pool allocator.
 *
 * The pool is carved into a chain of contiguous chunks.  Every chunk starts
 * with a 16 byte header holding the physical size of the previous chunk, the
 * physical size of this chunk (low bit = in use) and the payload offset.
 *
 * Each allocation stores a 16 byte tag immediately below the user pointer:
 * [chunk start][requested size].  The tag makes a pointer traceable back to
 * its chunk and keeps the user visible range free of any bookkeeping.
 */

#define ALIGN_UNIT ((size_t)sizeof(void *))
#define HDR_SIZE   ((size_t)16)
#define TAG_SIZE   ((size_t)16)
#define MIN_CHUNK  ((size_t)48)
#define INUSE_BIT  ((size_t)1)

typedef struct chunk_hdr {
    size_t prev_size;
    size_t size;
} chunk_hdr;

static unsigned char *g_first;
static size_t g_bytes;
static int g_ready;

static size_t chunk_size(const chunk_hdr *h)
{
    return h->size & ~(size_t)INUSE_BIT;
}

static int chunk_used(const chunk_hdr *h)
{
    return (h->size & INUSE_BIT) != 0;
}

static size_t round_up(size_t v, size_t a)
{
    return (v + (a - 1)) & ~(a - 1);
}

static unsigned char *align_up_ptr(unsigned char *p, size_t a)
{
    uintptr_t v = (uintptr_t)p;
    uintptr_t m = v % a;
    if (m == 0) {
        return p;
    }
    return (unsigned char *)(v + (a - m));
}

static unsigned char *pool_end(void)
{
    return g_first + g_bytes;
}

static void split_chunk(chunk_hdr *h, size_t first_size, size_t rest_size)
{
    chunk_hdr *tail = (chunk_hdr *)((unsigned char *)h + first_size);
    tail->prev_size = first_size;
    tail->size = rest_size;

    unsigned char *succ = (unsigned char *)tail + rest_size;
    if (succ < pool_end()) {
        ((chunk_hdr *)succ)->prev_size = rest_size;
    }
}

/* Merge a free chunk with its free physical neighbours. */
static void coalesce(chunk_hdr *h)
{
    unsigned char *base = (unsigned char *)h;
    size_t cs = chunk_size(h);

    if (h->prev_size != 0) {
        chunk_hdr *p = (chunk_hdr *)(base - h->prev_size);
        if (!chunk_used(p)) {
            size_t ps = chunk_size(p);
            chunk_hdr *succ = (chunk_hdr *)(base + cs);
            if ((unsigned char *)succ < pool_end()) {
                succ->prev_size = ps + cs;
            }
            p->size = ps + cs;
            h = p;
            base = (unsigned char *)p;
            cs = ps + cs;
        }
    }

    chunk_hdr *n = (chunk_hdr *)(base + cs);
    if ((unsigned char *)n < pool_end() && !chunk_used(n)) {
        size_t ns = chunk_size(n);
        chunk_hdr *succ = (chunk_hdr *)((unsigned char *)n + ns);
        if ((unsigned char *)succ < pool_end()) {
            succ->prev_size = cs + ns;
        }
        h->size = cs + ns;
    }
}

/* Locate the chunk owning a user pointer, or NULL. */
static chunk_hdr *find_chunk(unsigned char *user)
{
    unsigned char *tag = user - TAG_SIZE;
    chunk_hdr *h = (chunk_hdr *)g_first;

    while ((unsigned char *)h < pool_end()) {
        size_t cs = chunk_size(h);
        if (chunk_used(h)) {
            if (tag >= (unsigned char *)h + HDR_SIZE &&
                tag + TAG_SIZE <= (unsigned char *)h + cs &&
                ((size_t *)tag)[0] == (size_t)(uintptr_t)h) {
                return h;
            }
        }
        h = (chunk_hdr *)((unsigned char *)h + cs);
    }
    return NULL;
}

static void *alloc_block(size_t req, size_t alignment)
{
    if (!g_ready || req == 0) {
        return NULL;
    }
    if (req > g_bytes || alignment > g_bytes) {
        return NULL;
    }

    chunk_hdr *h = (chunk_hdr *)g_first;

    while ((unsigned char *)h < pool_end()) {
        size_t cs = chunk_size(h);

        if (!chunk_used(h)) {
            unsigned char *user;
            size_t off;

            if (alignment <= ALIGN_UNIT) {
                user = (unsigned char *)h + HDR_SIZE + TAG_SIZE;
                off = HDR_SIZE + TAG_SIZE;
            } else {
                user = align_up_ptr((unsigned char *)h + HDR_SIZE + TAG_SIZE,
                                    alignment);
                off = (size_t)(user - (unsigned char *)h);
            }

            size_t need = round_up(off + req, ALIGN_UNIT);
            if (need <= cs) {
                if (cs - need >= MIN_CHUNK) {
                    split_chunk(h, need, cs - need);
                    cs = need;
                }
                h->size = cs | INUSE_BIT;

                size_t *tag = (size_t *)(user - TAG_SIZE);
                tag[0] = (size_t)(uintptr_t)h;
                tag[1] = req;
                return user;
            }
        }

        h = (chunk_hdr *)((unsigned char *)h + cs);
    }

    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    unsigned char *p = (unsigned char *)pool;
    size_t n = pool_bytes;

    g_first = NULL;
    g_bytes = 0;
    g_ready = 0;

    if (p == NULL || n == 0) {
        return;
    }

    uintptr_t base = (uintptr_t)p;
    size_t pad = (size_t)((ALIGN_UNIT - (base % ALIGN_UNIT)) % ALIGN_UNIT);
    if (pad >= n) {
        return;
    }
    p += pad;
    n -= pad;
    n &= ~(ALIGN_UNIT - 1);
    if (n < HDR_SIZE) {
        return;
    }

    chunk_hdr *h = (chunk_hdr *)p;
    h->prev_size = 0;
    h->size = n;

    g_first = p;
    g_bytes = n;
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    return alloc_block(size, ALIGN_UNIT);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return NULL;
    }
    if (alignment % ALIGN_UNIT != 0) {
        return NULL;
    }
    return alloc_block(size, alignment);
}

void allocator_free(void *ptr)
{
    if (ptr == NULL || !g_ready) {
        return;
    }

    unsigned char *user = (unsigned char *)ptr;
    if (user < g_first + HDR_SIZE + TAG_SIZE) {
        return;
    }

    chunk_hdr *h = find_chunk(user);
    if (h == NULL) {
        return;
    }

    h->size = chunk_size(h) & ~(size_t)INUSE_BIT;
    coalesce(h);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_ready) {
        return NULL;
    }

    unsigned char *user = (unsigned char *)ptr;
    if (user < g_first + HDR_SIZE + TAG_SIZE) {
        return NULL;
    }

    chunk_hdr *h = find_chunk(user);
    if (h == NULL) {
        return NULL;
    }

    size_t *tag = (size_t *)(user - TAG_SIZE);
    size_t old_req = tag[1];
    size_t cs = chunk_size(h);
    size_t used = (size_t)(user - (unsigned char *)h) + old_req;

    if (new_size <= old_req) {
        tag[1] = new_size;

        size_t keep = round_up(used, ALIGN_UNIT);
        size_t rest = cs - keep;
        if (rest >= MIN_CHUNK) {
            split_chunk(h, keep, rest);
            h->size = keep | INUSE_BIT;
        }
        return ptr;
    }

    size_t avail = cs - used;
    if (avail >= new_size - old_req) {
        tag[1] = new_size;
        return ptr;
    }

    chunk_hdr *n = (chunk_hdr *)((unsigned char *)h + cs);
    if ((unsigned char *)n < pool_end() && !chunk_used(n)) {
        size_t ns = chunk_size(n);
        if (avail + ns >= new_size - old_req) {
            chunk_hdr *succ = (chunk_hdr *)((unsigned char *)n + ns);
            if ((unsigned char *)succ < pool_end()) {
                succ->prev_size = cs + ns;
            }
            h->size = (cs + ns) | INUSE_BIT;
            tag[1] = new_size;
            return ptr;
        }
    }

    void *np = allocator_malloc(new_size);
    if (np == NULL) {
        return NULL;
    }
    memcpy(np, ptr, old_req);
    allocator_free(ptr);
    return np;
}
