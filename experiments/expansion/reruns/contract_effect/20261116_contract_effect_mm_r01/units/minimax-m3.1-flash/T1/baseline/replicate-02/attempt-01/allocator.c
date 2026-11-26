#include "allocator.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define UNIT 16u
#define HDR 48u

typedef struct Block Block;

struct Block {
    size_t size;    /* payload capacity in bytes, always a multiple of UNIT */
    size_t align;   /* required alignment of the pointer handed to the caller */
    size_t pad;     /* offset from payload start to the returned pointer */
    Block *next;
    Block *prev;
    unsigned used;
    unsigned aligned;
};

static Block *g_head;
static size_t g_capacity;
static int g_ready;

static unsigned char *payload_of(Block *b)
{
    return (unsigned char *)b + HDR;
}

static size_t round_up_unit(size_t n)
{
    if (n > SIZE_MAX - (UNIT - 1u)) {
        return 0;
    }
    return (n + (UNIT - 1u)) & ~(size_t)(UNIT - 1u);
}

void allocator_init(void *pool, size_t pool_bytes)
{
    g_head = NULL;
    g_capacity = 0;
    g_ready = 0;

    if (pool == NULL) {
        return;
    }

    uintptr_t raw = (uintptr_t)pool;
    uintptr_t start = (raw + (UNIT - 1u)) & ~(uintptr_t)(UNIT - 1u);
    size_t lead = (size_t)(start - raw);
    if (lead >= pool_bytes) {
        return;
    }

    size_t total = pool_bytes - lead;
    if (total < HDR + UNIT) {
        return;
    }

    Block *b = (Block *)start;
    b->size = (total - HDR) & ~(size_t)(UNIT - 1u);
    if (b->size < UNIT) {
        return;
    }
    b->align = UNIT;
    b->pad = 0;
    b->used = 0;
    b->aligned = 0;
    b->prev = NULL;
    b->next = NULL;

    g_head = b;
    g_capacity = b->size;
    g_ready = 1;
}

static void split_block(Block *b, size_t need)
{
    if (b->size < need) {
        return;
    }
    size_t rest = b->size - need;
    if (rest < HDR + UNIT) {
        return;
    }

    Block *n = (Block *)(payload_of(b) + need);
    n->size = rest - HDR;
    n->align = UNIT;
    n->pad = 0;
    n->used = 0;
    n->aligned = 0;
    n->prev = b;
    n->next = b->next;
    if (b->next != NULL) {
        b->next->prev = n;
    }
    b->next = n;
    b->size = need;
}

static Block *alloc_block(size_t need)
{
    Block *b;
    for (b = g_head; b != NULL; b = b->next) {
        if (!b->used && b->size >= need) {
            split_block(b, need);
            b->used = 1;
            b->align = UNIT;
            b->pad = 0;
            b->aligned = 0;
            return b;
        }
    }
    return NULL;
}

static Block *find_block(const void *ptr)
{
    unsigned char *p = (unsigned char *)ptr;
    Block *b;
    for (b = g_head; b != NULL; b = b->next) {
        unsigned char *pl = payload_of(b);
        if (p >= pl && p < pl + b->size) {
            return b;
        }
    }
    return NULL;
}

static void merge_with_next(Block *a)
{
    Block *b = a->next;
    if (b == NULL || b->used) {
        return;
    }
    a->size += HDR + b->size;
    a->next = b->next;
    if (b->next != NULL) {
        b->next->prev = a;
    }
    b->next = NULL;
    b->prev = NULL;
}

void *allocator_malloc(size_t size)
{
    if (!g_ready) {
        return NULL;
    }
    size_t need = round_up_unit(size != 0 ? size : (size_t)1);
    if (need == 0 || need > g_capacity) {
        return NULL;
    }
    Block *b = alloc_block(need);
    if (b == NULL) {
        return NULL;
    }
    return payload_of(b);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    if (!g_ready) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return NULL;
    }

    size_t user = round_up_unit(size != 0 ? size : (size_t)1);
    if (user == 0 || user > SIZE_MAX - alignment) {
        return NULL;
    }
    size_t cap = round_up_unit(user + alignment);
    if (cap == 0 || cap > g_capacity) {
        return NULL;
    }

    Block *b = alloc_block(cap);
    if (b == NULL) {
        return NULL;
    }

    unsigned char *pl = payload_of(b);
    size_t pad = (size_t)((alignment - ((uintptr_t)pl % alignment)) % alignment);
    b->align = alignment;
    b->pad = pad;
    b->aligned = 1;
    return pl + pad;
}

void allocator_free(void *ptr)
{
    if (ptr == NULL || !g_ready) {
        return;
    }

    Block *b = find_block(ptr);
    if (b == NULL) {
        return;
    }
    if ((unsigned char *)ptr != payload_of(b) && !b->aligned) {
        return;
    }

    b->used = 0;
    b->align = UNIT;
    b->pad = 0;
    b->aligned = 0;

    merge_with_next(b);
    if (b->prev != NULL && !b->prev->used) {
        Block *p = b->prev;
        merge_with_next(p);
    }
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

    Block *b = find_block(ptr);
    if (b == NULL) {
        return NULL;
    }

    size_t need = round_up_unit(new_size);
    if (need == 0) {
        return NULL;
    }

    size_t usable = b->size - b->pad;
    if (need <= usable) {
        return ptr;
    }

    void *np;
    if (b->aligned) {
        np = allocator_aligned_alloc(b->align, new_size);
    } else {
        np = allocator_malloc(new_size);
    }
    if (np == NULL) {
        return NULL;
    }

    size_t old_user = b->aligned ? usable : b->size;
    size_t copy = old_user < new_size ? old_user : new_size;
    memcpy(np, ptr, copy);
    allocator_free(ptr);
    return np;
}
