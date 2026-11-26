#include "allocator.h"

#include <stdint.h>
#include <string.h>

#define ALIGNMENT       ((size_t)8)
#define MIN_PAYLOAD     ((size_t)8)
#define BLK_MAGIC       UINT64_C(0x424C4B31424C4B31)
#define SEC_MAGIC       UINT64_C(0x53454331424C4B31)

typedef struct blk Blk;

typedef struct blk {
    uint64_t magic;
    uint64_t size;   /* payload capacity in bytes */
    uint64_t req;    /* bytes requested by the caller */
    uint64_t off;    /* offset of the user pointer inside the payload */
    uint64_t used;   /* 0 = free, 1 = allocated */
    Blk *prev;       /* previous block in physical order */
    Blk *next;       /* next block in physical order */
    Blk *fnext;      /* next free block (address ordered) */
    Blk *fprev;      /* previous free block */
} Blk;

typedef struct sec {
    uint64_t magic;
    uint64_t req;
    Blk *owner;
    uint64_t pad;
} Sec;

#define HDR     (sizeof(Blk))
#define SEC_SIZE (sizeof(Sec))

static unsigned char *g_region;
static unsigned char *g_region_end;
static Blk *g_head;
static Blk *g_tail;
static Blk *g_free;
static int g_ready;

static int align_up_checked(size_t v, size_t a, size_t *out)
{
    size_t rem = v & (a - 1);
    if (rem == 0) {
        *out = v;
        return 1;
    }
    if (v > SIZE_MAX - (a - rem)) {
        return 0;
    }
    *out = v + (a - rem);
    return 1;
}

static void free_list_remove(Blk *b)
{
    if (b->fprev) {
        b->fprev->fnext = b->fnext;
    } else if (g_free == b) {
        g_free = b->fnext;
    }
    if (b->fnext) {
        b->fnext->fprev = b->fprev;
    }
    b->fnext = NULL;
    b->fprev = NULL;
}

static void free_list_insert(Blk *b)
{
    Blk *p;

    b->fprev = NULL;
    b->fnext = NULL;
    if (!g_free) {
        g_free = b;
        return;
    }
    if ((unsigned char *)b < (unsigned char *)g_free) {
        b->fnext = g_free;
        b->fprev = NULL;
        g_free->fprev = b;
        g_free = b;
        return;
    }
    p = g_free;
    while (p->fnext && (unsigned char *)p->fnext < (unsigned char *)b) {
        p = p->fnext;
    }
    b->fprev = p;
    b->fnext = p->fnext;
    if (p->fnext) {
        p->fnext->fprev = b;
    }
    p->fnext = b;
}

/* Takes a free block and turns it into an allocation of need_cap payload bytes. */
static unsigned char *carve(Blk *b, size_t need_cap, size_t off, size_t user_size)
{
    size_t rem;

    free_list_remove(b);
    rem = b->size - need_cap;
    if (rem >= HDR + MIN_PAYLOAD) {
        Blk *nb = (Blk *)((unsigned char *)b + HDR + need_cap);
        nb->magic = BLK_MAGIC;
        nb->size = rem - HDR;
        nb->req = 0;
        nb->off = 0;
        nb->used = 0;
        nb->prev = b;
        nb->next = b->next;
        if (b->next) {
            b->next->prev = nb;
        } else {
            g_tail = nb;
        }
        b->next = nb;
        b->size = need_cap;
        free_list_insert(nb);
    }
    b->used = 1;
    b->req = user_size;
    b->off = off;
    return (unsigned char *)b + HDR + off;
}

static Blk *find_plain(size_t need)
{
    Blk *b;
    for (b = g_free; b; b = b->fnext) {
        if (b->size >= need) {
            return b;
        }
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t start, end;
    size_t payload;
    Blk *b;

    g_ready = 0;
    g_region = NULL;
    g_region_end = NULL;
    g_head = NULL;
    g_tail = NULL;
    g_free = NULL;

    if (!pool || pool_bytes == 0) {
        return;
    }

    start = ((uintptr_t)pool + (ALIGNMENT - 1)) & ~(uintptr_t)(ALIGNMENT - 1);
    end = ((uintptr_t)pool + pool_bytes) & ~(uintptr_t)(ALIGNMENT - 1);
    if (end <= start) {
        return;
    }

    payload = (size_t)(end - start);
    if (payload < HDR + MIN_PAYLOAD) {
        return;
    }
    payload -= HDR;
    payload &= ~(ALIGNMENT - 1);
    if (payload < MIN_PAYLOAD) {
        return;
    }

    b = (Blk *)start;
    b->magic = BLK_MAGIC;
    b->size = payload;
    b->req = 0;
    b->off = 0;
    b->used = 0;
    b->prev = NULL;
    b->next = NULL;
    b->fnext = NULL;
    b->fprev = NULL;

    g_region = (unsigned char *)start;
    g_region_end = (unsigned char *)(start + HDR + payload);
    g_head = b;
    g_tail = b;
    g_free = b;
    g_ready = 1;
}

void *allocator_malloc(size_t size)
{
    size_t need;
    Blk *b;

    if (!g_ready || size == 0) {
        return NULL;
    }
    if (!align_up_checked(size, ALIGNMENT, &need)) {
        return NULL;
    }
    b = find_plain(need);
    if (!b) {
        return NULL;
    }
    return carve(b, need, 0, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    size_t need, region_size;
    Blk *b;

    if (!g_ready) {
        return NULL;
    }
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0) {
        return NULL;
    }
    if (size == 0) {
        return NULL;
    }
    if (!align_up_checked(size, ALIGNMENT, &need)) {
        return NULL;
    }
    region_size = (size_t)(g_region_end - g_region);
    if (need > region_size || alignment > region_size) {
        return NULL;
    }
    if (alignment == sizeof(void *)) {
        return allocator_malloc(size);
    }

    for (b = g_free; b; b = b->fnext) {
        uintptr_t f = (uintptr_t)b + HDR;
        uintptr_t d = (alignment - (f % alignment)) % alignment;
        uintptr_t k;

        if (d < SEC_SIZE) {
            k = (SEC_SIZE - d + alignment - 1) / alignment;
            d += k * alignment;
        }
        if (d > SIZE_MAX - need || b->size < (size_t)d + need) {
            continue;
        }
        {
            unsigned char *p = carve(b, (size_t)d + need, (size_t)d, size);
            Sec *s = (Sec *)(p - SEC_SIZE);
            s->magic = SEC_MAGIC;
            s->req = size;
            s->owner = b;
            s->pad = 0;
            return p;
        }
    }
    return NULL;
}

/* Resolves a user pointer to its block, handling both plain and aligned blocks. */
static Blk *resolve(void *ptr, uint64_t *old_size, int *is_aligned)
{
    unsigned char *p = (unsigned char *)ptr;
    Sec *s;
    Blk *b;

    *is_aligned = 0;
    s = (Sec *)(p - SEC_SIZE);
    if (s->magic == SEC_MAGIC) {
        b = s->owner;
        if (!b || b->magic != BLK_MAGIC || b->used != 1) {
            return NULL;
        }
        if ((unsigned char *)b < g_region ||
            (unsigned char *)b + HDR + SEC_SIZE > p ||
            p > (unsigned char *)b + HDR + b->size ||
            p != (unsigned char *)b + HDR + b->off) {
            return NULL;
        }
        *old_size = s->req;
        *is_aligned = 1;
        return b;
    }
    b = (Blk *)(p - HDR);
    if ((unsigned char *)b < g_region ||
        b->magic != BLK_MAGIC || b->used != 1 || b->off != 0) {
        return NULL;
    }
    *old_size = b->req;
    return b;
}

void allocator_free(void *ptr)
{
    uint64_t old_size;
    int is_aligned;
    Blk *b, *nx, *pv;

    if (!g_ready || !ptr) {
        return;
    }
    if ((unsigned char *)ptr < g_region || (unsigned char *)ptr >= g_region_end) {
        return;
    }
    b = resolve(ptr, &old_size, &is_aligned);
    if (!b) {
        return;
    }
    if (is_aligned) {
        ((Sec *)((unsigned char *)ptr - SEC_SIZE))->magic = 0;
    }

    b->used = 0;
    b->req = 0;
    b->off = 0;

    nx = b->next;
    if (nx && nx->used == 0) {
        free_list_remove(nx);
        b->size += HDR + nx->size;
        b->next = nx->next;
        if (nx->next) {
            nx->next->prev = b;
        } else {
            g_tail = b;
        }
        nx->magic = 0;
    }

    pv = b->prev;
    if (pv && pv->used == 0) {
        free_list_remove(pv);
        pv->size += HDR + b->size;
        pv->next = b->next;
        if (b->next) {
            b->next->prev = pv;
        } else {
            g_tail = pv;
        }
        b->magic = 0;
        b = pv;
    }

    free_list_insert(b);
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    uint64_t old_size;
    int is_aligned;
    Blk *b, *nx;
    size_t need, req_cap, off;
    Sec *s;

    if (!ptr) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (!g_ready) {
        return NULL;
    }
    if ((unsigned char *)ptr < g_region || (unsigned char *)ptr >= g_region_end) {
        return NULL;
    }
    b = resolve(ptr, &old_size, &is_aligned);
    if (!b) {
        return NULL;
    }
    s = is_aligned ? (Sec *)((unsigned char *)ptr - SEC_SIZE) : NULL;

    if (!align_up_checked(new_size, ALIGNMENT, &need)) {
        return NULL;
    }
    off = b->off;
    if (off > SIZE_MAX - need) {
        return NULL;
    }
    req_cap = off + need;

    if (req_cap <= b->size) {
        b->req = new_size;
        if (s) {
            s->req = new_size;
        }
        return ptr;
    }

    nx = b->next;
    if (nx && nx->used == 0 && b->size <= SIZE_MAX - HDR &&
        b->size + HDR + nx->size >= req_cap) {
        size_t rem;
        free_list_remove(nx);
        b->size += HDR + nx->size;
        b->next = nx->next;
        if (nx->next) {
            nx->next->prev = b;
        } else {
            g_tail = b;
        }
        nx->magic = 0;
        /* hand the unused remainder back to the pool instead of hoarding it */
        rem = b->size - req_cap;
        if (rem >= HDR + MIN_PAYLOAD) {
            Blk *nb = (Blk *)((unsigned char *)b + HDR + req_cap);
            nb->magic = BLK_MAGIC;
            nb->size = rem - HDR;
            nb->req = 0;
            nb->off = 0;
            nb->used = 0;
            nb->prev = b;
            nb->next = b->next;
            if (b->next) {
                b->next->prev = nb;
            } else {
                g_tail = nb;
            }
            b->next = nb;
            b->size = req_cap;
            free_list_insert(nb);
        }
        b->req = new_size;
        if (s) {
            s->req = new_size;
        }
        return ptr;
    }

    {
        void *np = allocator_malloc(new_size);
        size_t copy;
        if (!np) {
            return NULL;
        }
        copy = (old_size < (uint64_t)new_size) ? (size_t)old_size : new_size;
        if (copy) {
            memcpy(np, ptr, copy);
        }
        allocator_free(ptr);
        return np;
    }
}
