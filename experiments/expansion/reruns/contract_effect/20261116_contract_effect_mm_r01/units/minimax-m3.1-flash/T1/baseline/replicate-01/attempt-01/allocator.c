#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGN_UNIT 32u
#define ALIGN_MASK (ALIGN_UNIT - 1u)

#define MAGIC_USED 0xB10CB10CB10CB10CUL
#define MAGIC_FREE 0xF0EEF0EEF0EEF0EEUL
#define MAGIC_ALIGNED 0xA11ED5A11ED5A11EUL

typedef struct blk blk_t;

struct blk {
    size_t size;
    blk_t *prev;
    blk_t *next;
    uint64_t magic;
};

typedef struct {
    uint64_t magic;
    blk_t *blk;
    size_t size;
    size_t alignment;
} footer_t;

_Static_assert(sizeof(blk_t) % ALIGN_UNIT == 0, "block header must be unit sized");
_Static_assert(sizeof(footer_t) % ALIGN_UNIT == 0, "footer must be unit sized");

static unsigned char *g_pool_base;
static unsigned char *g_pool_limit;
static size_t g_pool_capacity;
static blk_t *g_head;
static blk_t *g_tail;

static void *align_up_ptr(void *p, size_t alignment) {
    uintptr_t v = (uintptr_t)p;
    v = (v + (alignment - 1u)) & ~(uintptr_t)(alignment - 1u);
    return (void *)v;
}

static int round_up_unit(size_t v, size_t *out) {
    if (v > SIZE_MAX - (size_t)ALIGN_MASK) {
        return 0;
    }
    *out = (v + (size_t)ALIGN_MASK) & ~(size_t)ALIGN_MASK;
    return 1;
}

static int in_pool(const void *p) {
    if (!g_pool_base || !p) {
        return 0;
    }
    return (const unsigned char *)p >= g_pool_base &&
           (const unsigned char *)p < g_pool_limit;
}

static blk_t *block_of_payload(const void *payload) {
    blk_t *b = (blk_t *)((unsigned char *)payload - sizeof(blk_t));
    if (!in_pool(b) || (b->magic != MAGIC_USED && b->magic != MAGIC_FREE)) {
        return NULL;
    }
    return b;
}

static footer_t *footer_of_payload(const void *payload) {
    return (footer_t *)((unsigned char *)payload - sizeof(footer_t));
}

static int is_aligned_payload(const void *payload, footer_t **out) {
    footer_t *f = footer_of_payload(payload);
    if (!in_pool(f) || f->magic != MAGIC_ALIGNED) {
        return 0;
    }
    if (!in_pool(f->blk)) {
        return 0;
    }
    *out = f;
    return 1;
}

static void split_block(blk_t *b, size_t need) {
    if (b->size < need + sizeof(blk_t) + ALIGN_UNIT) {
        return;
    }
    blk_t *nb = (blk_t *)((unsigned char *)b + sizeof(blk_t) + need);
    nb->size = b->size - need - sizeof(blk_t);
    nb->magic = MAGIC_FREE;
    nb->prev = b;
    nb->next = b->next;
    if (b->next) {
        b->next->prev = nb;
    } else {
        g_tail = nb;
    }
    b->next = nb;
    b->size = need;
}

static void release_block(blk_t *b) {
    b->magic = MAGIC_FREE;

    if (b->next && b->next->magic == MAGIC_FREE) {
        blk_t *n = b->next;
        b->size += sizeof(blk_t) + n->size;
        b->next = n->next;
        if (n->next) {
            n->next->prev = b;
        } else {
            g_tail = b;
        }
        n->magic = 0;
    }

    if (b->prev && b->prev->magic == MAGIC_FREE) {
        blk_t *p = b->prev;
        p->size += sizeof(blk_t) + b->size;
        p->next = b->next;
        if (b->next) {
            b->next->prev = p;
        } else {
            g_tail = p;
        }
        b->magic = 0;
        b = p;
    }
}

void allocator_init(void *pool, size_t pool_bytes) {
    g_pool_base = NULL;
    g_pool_limit = NULL;
    g_pool_capacity = 0;
    g_head = NULL;
    g_tail = NULL;

    if (!pool || pool_bytes < sizeof(blk_t) + ALIGN_UNIT) {
        return;
    }

    unsigned char *base = align_up_ptr(pool, ALIGN_UNIT);
    size_t offset = (size_t)((unsigned char *)base - (unsigned char *)pool);
    if (pool_bytes <= offset) {
        return;
    }
    size_t available = pool_bytes - offset;
    if (available < sizeof(blk_t)) {
        return;
    }

    size_t payload = (available - sizeof(blk_t)) & ~(size_t)ALIGN_MASK;
    if (payload < ALIGN_UNIT) {
        return;
    }

    blk_t *b = (blk_t *)base;
    b->size = payload;
    b->prev = NULL;
    b->next = NULL;
    b->magic = MAGIC_FREE;

    g_pool_base = base;
    g_pool_limit = base + sizeof(blk_t) + payload;
    g_pool_capacity = payload;
    g_head = b;
    g_tail = b;
}

void *allocator_malloc(size_t size) {
    if (!g_pool_base) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }
    size_t need;
    if (!round_up_unit(size, &need) || need < ALIGN_UNIT) {
        need = ALIGN_UNIT;
    }
    if (need > g_pool_capacity) {
        return NULL;
    }

    for (blk_t *b = g_head; b; b = b->next) {
        if (b->magic != MAGIC_FREE || b->size < need) {
            continue;
        }
        split_block(b, need);
        b->magic = MAGIC_USED;
        return (unsigned char *)b + sizeof(blk_t);
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!g_pool_base) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return NULL;
    }
    if (alignment < ALIGN_UNIT) {
        alignment = ALIGN_UNIT;
    }
    if (alignment > g_pool_capacity || alignment > (SIZE_MAX >> 1)) {
        return NULL;
    }
    if (size == 0) {
        size = 1;
    }
    if (size > g_pool_capacity) {
        return NULL;
    }

    for (blk_t *b = g_head; b; b = b->next) {
        if (b->magic != MAGIC_FREE) {
            continue;
        }
        unsigned char *payload = (unsigned char *)b + sizeof(blk_t);
        uintptr_t start = (uintptr_t)align_up_ptr(payload + sizeof(footer_t), alignment);
        size_t span = (size_t)(start - (uintptr_t)payload) + size;
        size_t need;
        if (!round_up_unit(span, &need)) {
            continue;
        }
        if (b->size < need) {
            continue;
        }

        split_block(b, need);
        b->magic = MAGIC_USED;

        footer_t *f = (footer_t *)(start - sizeof(footer_t));
        f->magic = MAGIC_ALIGNED;
        f->blk = b;
        f->size = size;
        f->alignment = alignment;
        return (void *)start;
    }
    return NULL;
}

void allocator_free(void *ptr) {
    if (!ptr || !in_pool(ptr)) {
        return;
    }

    footer_t *f;
    if (is_aligned_payload(ptr, &f)) {
        blk_t *b = f->blk;
        f->magic = 0;
        if (b->magic == MAGIC_USED) {
            release_block(b);
        }
        return;
    }

    blk_t *b = block_of_payload(ptr);
    if (!b || b->magic != MAGIC_USED) {
        return;
    }
    release_block(b);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!in_pool(ptr)) {
        return NULL;
    }

    footer_t *f;
    if (is_aligned_payload(ptr, &f)) {
        size_t old_size = f->size;
        size_t alignment = f->alignment;
        void *np = allocator_aligned_alloc(alignment, new_size);
        if (!np) {
            return NULL;
        }
        memcpy(np, ptr, old_size < new_size ? old_size : new_size);
        allocator_free(ptr);
        return np;
    }

    blk_t *b = block_of_payload(ptr);
    if (!b || b->magic != MAGIC_USED) {
        return NULL;
    }

    size_t capacity = b->size;
    if (new_size <= capacity) {
        return ptr;
    }

    void *np = allocator_malloc(new_size);
    if (!np) {
        return NULL;
    }
    memcpy(np, ptr, capacity < new_size ? capacity : new_size);
    release_block(b);
    return np;
}
