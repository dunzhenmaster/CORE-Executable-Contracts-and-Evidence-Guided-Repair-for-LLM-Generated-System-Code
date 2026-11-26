#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALLOC_ALIGN 16
#define HDR_SIZE 48
#define MIN_BLOCK (HDR_SIZE + ALLOC_ALIGN)
#define MAGIC_USED 0x5aa5c0deu
#define MAGIC_FREE 0x1f2e3d4cu

typedef struct block block_t;

struct block {
    size_t size;       /* total bytes of the block, multiple of ALLOC_ALIGN */
    block_t *prev;
    block_t *next;
    size_t alloc_size; /* requested payload bytes */
    uint32_t used;
    uint32_t magic;
    uint64_t reserved;
};

static unsigned char *g_base;
static size_t g_total;
static block_t *g_head;

static size_t round_up(size_t v, size_t a)
{
    if (v > SIZE_MAX - (a - 1)) {
        return 0;
    }
    return (v + (a - 1)) & ~(a - 1);
}

static int pool_contains(const void *p)
{
    const unsigned char *c = (const unsigned char *)p;
    return g_base != NULL && c >= g_base && c < g_base + g_total;
}

static block_t *block_of(void *user)
{
    unsigned char *p = (unsigned char *)user;
    size_t user_off;
    block_t *b;

    if (p == NULL || p - 8 < (unsigned char *)g_base) {
        return NULL;
    }
    memcpy(&user_off, p - 8, sizeof(user_off));
    if (user_off < HDR_SIZE) {
        return NULL;
    }
    b = (block_t *)(void *)(p - user_off);
    if (!pool_contains(b)) {
        return NULL;
    }
    if (b->magic != MAGIC_USED || b->used == 0) {
        return NULL;
    }
    if ((unsigned char *)b + user_off != p) {
        return NULL;
    }
    return b;
}

static void split_block(block_t *b, size_t total)
{
    block_t *rest;

    if (b->size < total || b->size - total < MIN_BLOCK) {
        return;
    }
    rest = (block_t *)(void *)((unsigned char *)b + total);
    rest->size = b->size - total;
    rest->prev = b;
    rest->next = b->next;
    rest->alloc_size = 0;
    rest->used = 0;
    rest->magic = MAGIC_FREE;
    rest->reserved = 0;
    if (b->next != NULL) {
        b->next->prev = rest;
    }
    b->next = rest;
    b->size = total;
}

static void *carve(block_t *b, size_t size, size_t user_off)
{
    size_t payload = round_up(size, ALLOC_ALIGN);
    size_t total;
    unsigned char *user;

    if (payload == 0 && size != 0) {
        return NULL;
    }
    total = round_up(user_off + payload, ALLOC_ALIGN);
    if (total == 0 || total > b->size) {
        return NULL;
    }
    split_block(b, total);
    b->used = 1;
    b->magic = MAGIC_USED;
    b->alloc_size = size;
    user = (unsigned char *)b + user_off;
    memcpy(user - 8, &user_off, sizeof(user_off));
    return user;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start = (uintptr_t)pool;
    uintptr_t aligned;
    size_t skip, total;
    block_t *b;

    g_base = NULL;
    g_total = 0;
    g_head = NULL;

    if (pool == NULL) {
        return;
    }
    aligned = (start + (ALLOC_ALIGN - 1)) & ~(uintptr_t)(ALLOC_ALIGN - 1);
    skip = (size_t)(aligned - start);
    if (skip >= pool_bytes) {
        return;
    }
    total = (pool_bytes - skip) / ALLOC_ALIGN * ALLOC_ALIGN;
    if (total < HDR_SIZE) {
        return;
    }
    b = (block_t *)(void *)aligned;
    b->size = total;
    b->prev = NULL;
    b->next = NULL;
    b->alloc_size = 0;
    b->used = 0;
    b->magic = MAGIC_FREE;
    b->reserved = 0;

    g_base = (unsigned char *)aligned;
    g_total = total;
    g_head = b;
}

void *allocator_malloc(size_t size)
{
    block_t *b;

    if (g_base == NULL) {
        return NULL;
    }
    if (size > SIZE_MAX - (ALLOC_ALIGN - 1)) {
        return NULL;
    }
    for (b = g_head; b != NULL; b = b->next) {
        if (!b->used) {
            void *p = carve(b, size, HDR_SIZE);
            if (p != NULL) {
                return p;
            }
        }
    }
    return NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    block_t *b;

    if (g_base == NULL || alignment == 0) {
        return NULL;
    }
    if (size > SIZE_MAX - (ALLOC_ALIGN - 1)) {
        return NULL;
    }
    for (b = g_head; b != NULL; b = b->next) {
        if (!b->used) {
            uintptr_t base = (uintptr_t)((unsigned char *)b + HDR_SIZE);
            size_t rem = (size_t)((alignment - (base % alignment)) % alignment);
            size_t user_off = HDR_SIZE + rem;
            void *p;

            if (user_off < HDR_SIZE) {
                continue;
            }
            p = carve(b, size, user_off);
            if (p != NULL) {
                return p;
            }
        }
    }
    return NULL;
}

void allocator_free(void *ptr)
{
    block_t *b, *nxt, *prv;

    b = block_of(ptr);
    if (b == NULL) {
        return;
    }
    b->used = 0;
    b->magic = MAGIC_FREE;
    b->alloc_size = 0;

    nxt = b->next;
    if (nxt != NULL && !nxt->used) {
        b->size += nxt->size;
        b->next = nxt->next;
        if (b->next != NULL) {
            b->next->prev = b;
        }
    }
    prv = b->prev;
    if (prv != NULL && !prv->used) {
        prv->size += b->size;
        prv->next = b->next;
        if (b->next != NULL) {
            b->next->prev = prv;
        }
        b = prv;
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    block_t *b, *nxt;
    size_t old_size, payload, total;
    unsigned char *user;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    b = block_of(ptr);
    if (b == NULL) {
        return NULL;
    }
    if (new_size > SIZE_MAX - (ALLOC_ALIGN - 1)) {
        return NULL;
    }
    old_size = b->alloc_size;
    user = (unsigned char *)ptr;
    payload = round_up(new_size, ALLOC_ALIGN);
    total = round_up((size_t)(user - (unsigned char *)b) + payload, ALLOC_ALIGN);
    if (total == 0) {
        return NULL;
    }

    if (total <= b->size) {
        split_block(b, total);
        b->alloc_size = new_size;
        return ptr;
    }

    nxt = b->next;
    if (nxt != NULL && !nxt->used) {
        size_t merged = b->size + nxt->size;
        if (merged >= total) {
            b->size = merged;
            b->next = nxt->next;
            if (b->next != NULL) {
                b->next->prev = b;
            }
            split_block(b, total);
            b->alloc_size = new_size;
            return ptr;
        }
    }

    {
        void *fresh = allocator_malloc(new_size);
        if (fresh == NULL) {
            return NULL;
        }
        memcpy(fresh, ptr, old_size < new_size ? old_size : new_size);
        allocator_free(ptr);
        return fresh;
    }
}
