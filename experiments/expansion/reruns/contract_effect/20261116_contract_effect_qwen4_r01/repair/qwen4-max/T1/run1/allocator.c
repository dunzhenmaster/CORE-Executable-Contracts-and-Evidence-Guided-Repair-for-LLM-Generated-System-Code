#include "allocator.h"

#include <stdint.h>
#include <string.h>

typedef struct Block {
    size_t size;               /* total block bytes, header + payload + footer */
    struct Block *prev;        /* previous physical block */
    struct Block *next_free;
    struct Block *prev_free;
    size_t payload_off;        /* bytes from block start to user pointer */
    size_t req_size;           /* requested usable size */
    size_t used;
} Block;

typedef char block_size_check[(sizeof(Block) % 8 == 0) ? 1 : -1];

#define HDR   sizeof(Block)
#define FOOT  sizeof(size_t)
#define MIN_BLOCK (HDR + FOOT + 8)

static unsigned char *pool_start;
static unsigned char *pool_end;
static Block *free_head;

static void set_footer(Block *b) {
    size_t s = b->size;
    memcpy((unsigned char *)b + b->size - FOOT, &s, FOOT);
}

static size_t get_footer(Block *b) {
    size_t s;
    memcpy(&s, (unsigned char *)b + b->size - FOOT, FOOT);
    return s;
}

static Block *next_phys(Block *b) {
    unsigned char *n = (unsigned char *)b + b->size;
    return (n < pool_end) ? (Block *)n : NULL;
}

static void fl_remove(Block *b) {
    if (b->prev_free) b->prev_free->next_free = b->next_free;
    else free_head = b->next_free;
    if (b->next_free) b->next_free->prev_free = b->prev_free;
    b->next_free = b->prev_free = NULL;
}

static void fl_insert(Block *b) {
    b->prev_free = NULL;
    b->next_free = free_head;
    if (free_head) free_head->prev_free = b;
    free_head = b;
}

void allocator_init(void *pool, size_t pool_bytes) {
    pool_start = pool_end = NULL;
    free_head = NULL;
    if (!pool) return;
    uintptr_t s = (uintptr_t)pool;
    size_t adj = (size_t)((8 - (s % 8)) % 8);
    if (pool_bytes <= adj) return;
    s += adj;
    size_t len = (pool_bytes - adj) & ~(size_t)7;
    if (len < MIN_BLOCK) return;
    pool_start = (unsigned char *)s;
    pool_end = pool_start + len;
    Block *b = (Block *)pool_start;
    b->size = len;
    b->prev = NULL;
    b->used = 0;
    b->payload_off = 0;
    b->req_size = 0;
    set_footer(b);
    fl_insert(b);
}

/* Split trailing remainder off free block n if it is large enough. */
static void split_trailing(Block *n, size_t need) {
    Block *after = next_phys(n);
    if (n->size - need >= MIN_BLOCK) {
        Block *r = (Block *)((unsigned char *)n + need);
        r->size = n->size - need;
        r->prev = n;
        r->used = 0;
        r->payload_off = 0;
        r->req_size = 0;
        n->size = need;
        if (after) after->prev = r;
        set_footer(r);
        fl_insert(r);
    } else if (after) {
        after->prev = n;
    }
}

static void *alloc_impl(size_t alignment, size_t size) {
    if (!pool_start || size == 0) return NULL;
    if (alignment == 0 || alignment % sizeof(void *) != 0 ||
        (alignment & (alignment - 1)) != 0) return NULL;
    if (size > (size_t)(pool_end - pool_start) ||
        alignment > (size_t)(pool_end - pool_start)) return NULL;

    size_t pool_len = (size_t)(pool_end - pool_start);
    for (Block *b = free_head; b; b = b->next_free) {
        uintptr_t base = (uintptr_t)b;
        uintptr_t user = (base + HDR + 8 + alignment - 1) & ~(uintptr_t)(alignment - 1);
        if (user - base > pool_len) continue;
        size_t front = (size_t)(user - 8 - HDR - base);
        size_t off, need;
        if (front >= MIN_BLOCK) {
            off = HDR + 8;
            need = (off + size + FOOT + 7) & ~(size_t)7;
            if (front + need > b->size) continue;
        } else {
            off = (size_t)(user - base);
            need = (off + size + FOOT + 7) & ~(size_t)7;
            if (need > b->size) continue;
        }

        size_t orig_size = b->size;
        fl_remove(b);
        Block *n;
        if (front >= MIN_BLOCK) {
            b->size = front;
            set_footer(b);
            fl_insert(b);
            n = (Block *)(base + front);
            n->prev = b;
            n->size = orig_size - front;
        } else {
            n = b;
        }
        n->used = 1;
        n->payload_off = off;
        n->req_size = size;
        split_trailing(n, need);
        set_footer(n);
        memcpy((unsigned char *)user - 8, &off, 8);
        return (void *)user;
    }
    return NULL;
}

void *allocator_malloc(size_t size) {
    return alloc_impl(sizeof(void *), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    return alloc_impl(alignment, size);
}

static Block *hdr_from_ptr(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;
    if (!pool_start || p < pool_start + HDR + 8 || p >= pool_end) return NULL;
    size_t off;
    memcpy(&off, p - 8, 8);
    if (off < HDR + 8 || off > (size_t)(p - pool_start)) return NULL;
    Block *h = (Block *)(p - off);
    if ((unsigned char *)h < pool_start || (unsigned char *)h >= pool_end) return NULL;
    if (!h->used || h->payload_off != off) return NULL;
    if (h->size < off + FOOT || get_footer(h) != h->size) return NULL;
    if ((unsigned char *)h + h->size > pool_end) return NULL;
    return h;
}

void allocator_free(void *ptr) {
    if (!ptr) return;
    Block *h = hdr_from_ptr(ptr);
    if (!h) return;
    h->used = 0;
    h->req_size = 0;

    Block *n = next_phys(h);
    if (n && !n->used) {
        fl_remove(n);
        h->size += n->size;
        Block *after = next_phys(h);
        if (after) after->prev = h;
        set_footer(h);
    }
    Block *p = h->prev;
    if (p && !p->used) {
        fl_remove(p);
        p->size += h->size;
        Block *after = next_phys(p);
        if (after) after->prev = p;
        set_footer(p);
        h = p;
    }
    fl_insert(h);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) return allocator_malloc(new_size);
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    Block *h = hdr_from_ptr(ptr);
    if (!h) return NULL;
    if (new_size > (size_t)(pool_end - pool_start)) return NULL;

    size_t cap = h->size - h->payload_off - FOOT;
    if (new_size <= cap) {
        h->req_size = new_size;
        return ptr;
    }
    Block *n = next_phys(h);
    if (n && !n->used) {
        size_t combined = h->size + n->size;
        if (h->payload_off + new_size + FOOT <= combined) {
            fl_remove(n);
            h->size = combined;
            Block *after = next_phys(h);
            if (after) after->prev = h;
            set_footer(h);
            h->req_size = new_size;
            return ptr;
        }
    }
    void *np = allocator_malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, h->req_size < new_size ? h->req_size : new_size);
    allocator_free(ptr);
    return np;
}