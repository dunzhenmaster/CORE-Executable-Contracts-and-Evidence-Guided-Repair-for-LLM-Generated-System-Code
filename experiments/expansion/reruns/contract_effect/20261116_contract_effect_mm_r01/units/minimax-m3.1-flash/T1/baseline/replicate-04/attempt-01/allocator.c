#include "allocator.h"

#include <stdint.h>
#include <string.h>

/*
 * Chunk layout (all chunk regions tile the pool contiguously):
 *
 *   [ slack ][ meta (32 bytes) ][ body ]
 *   ^
 *   chunk start
 *
 * The meta always sits immediately before the body it describes, so a body
 * pointer identifies its meta at (ptr - HDR_SIZE).  `slack` is the distance
 * from the chunk start to the meta, which lets any chunk start be recovered
 * from its meta.  Free chunks keep their meta at the chunk start; allocated
 * chunks may be pushed right by the alignment padding of aligned_alloc.
 */

#define HDR_SIZE    ((size_t)32)
#define GRAIN       ((size_t)16)
#define MIN_TOTAL   (HDR_SIZE + GRAIN)
#define MAGIC_ALLOC ((size_t)0x00A11CA7u)
#define MAGIC_FREE  ((size_t)0x00F2EEDu)

typedef struct meta {
    size_t total;   /* chunk bytes: slack + header + body */
    size_t slack;   /* chunk start -> meta distance */
    size_t magic;
    struct meta *next; /* free-list link (free chunks only) */
} meta_t;

static unsigned char *g_base;
static unsigned char *g_end;
static unsigned char *g_brk;
static meta_t *g_free_list;

static size_t round_up(size_t v, size_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

static size_t chunk_start_of(const meta_t *m) {
    return (size_t)((unsigned char *)m - m->slack);
}

/* Smallest offset >= cs where (offset + HDR_SIZE) is a multiple of align. */
static size_t meta_position(size_t cs, size_t align) {
    size_t want = (align - (HDR_SIZE % align)) % align;
    size_t delta = (want + align - (cs % align)) % align;
    return cs + delta;
}

/* Free list is kept sorted by chunk start. */
static void fl_insert(meta_t *m) {
    size_t cs = chunk_start_of(m);
    meta_t **pp = &g_free_list;

    while (*pp) {
        if (chunk_start_of(*pp) > cs) {
            break;
        }
        pp = &(*pp)->next;
    }
    m->next = *pp;
    *pp = m;
}

static void fl_remove(meta_t *m) {
    meta_t **pp = &g_free_list;

    while (*pp) {
        if (*pp == m) {
            *pp = m->next;
            m->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static meta_t *fl_find_exact(size_t cs) {
    meta_t *f;

    for (f = g_free_list; f; f = f->next) {
        size_t fcs = chunk_start_of(f);
        if (fcs == cs) {
            return f;
        }
        if (fcs > cs) {
            break;
        }
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t raw;
    uintptr_t aligned;
    size_t skip;
    size_t usable;

    g_base = NULL;
    g_end = NULL;
    g_brk = NULL;
    g_free_list = NULL;

    if (pool == NULL || pool_bytes < MIN_TOTAL) {
        return;
    }

    raw = (uintptr_t)pool;
    aligned = (raw + (GRAIN - 1u)) & ~(uintptr_t)(GRAIN - 1u);
    skip = (size_t)(aligned - raw);
    if (pool_bytes <= skip) {
        return;
    }
    usable = pool_bytes - skip;

    g_base = (unsigned char *)aligned;
    g_end = g_base + usable;
    g_brk = g_base;
}

static void *alloc_bytes(size_t size, size_t align) {
    size_t need;
    meta_t *m;
    meta_t **pp;
    size_t cs;
    size_t total;
    size_t mpos;
    size_t payload;

    if (g_base == NULL) {
        return NULL;
    }
    if (align < GRAIN) {
        align = GRAIN;
    }
    if ((align & (align - 1u)) != 0u) {
        return NULL;
    }
    if (size == 0u) {
        size = 1u;
    }
    if (size > (SIZE_MAX / 4u)) {
        return NULL;
    }
    need = round_up(size, GRAIN);

    for (pp = &g_free_list; *pp != NULL; pp = &(*pp)->next) {
        meta_t *f = *pp;
        size_t fcs = chunk_start_of(f);
        size_t ftotal = f->total;
        size_t fmpos = meta_position(fcs, align);

        if (fmpos + HDR_SIZE + need > fcs + ftotal) {
            continue;
        }

        *pp = f->next;
        cs = fcs;
        total = ftotal;
        mpos = fmpos;
        payload = mpos + HDR_SIZE;

        if (payload + need < cs + total) {
            size_t left = cs + total - (payload + need);
            if (left >= MIN_TOTAL) {
                meta_t *lf = (meta_t *)(payload + need);
                lf->total = left;
                lf->slack = 0u;
                lf->magic = MAGIC_FREE;
                lf->next = NULL;
                fl_insert(lf);
            }
        }

        m = (meta_t *)mpos;
        m->total = payload + need - cs;
        m->slack = mpos - cs;
        m->magic = MAGIC_ALLOC;
        m->next = NULL;
        return (void *)payload;
    }

    cs = (size_t)g_brk;
    mpos = meta_position(cs, align);
    payload = mpos + HDR_SIZE;
    if (payload + need > (size_t)g_end) {
        return NULL;
    }
    g_brk = (unsigned char *)(payload + need);

    m = (meta_t *)mpos;
    m->total = payload + need - cs;
    m->slack = mpos - cs;
    m->magic = MAGIC_ALLOC;
    m->next = NULL;
    return (void *)payload;
}

void *allocator_malloc(size_t size) {
    return alloc_bytes(size, GRAIN);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0u) {
        return NULL;
    }
    return alloc_bytes(size, alignment);
}

void allocator_free(void *ptr) {
    unsigned char *p = (unsigned char *)ptr;
    meta_t *m;
    size_t cs;
    size_t total;
    meta_t **pp;
    meta_t *prev;
    meta_t *succ;

    if (ptr == NULL || g_base == NULL) {
        return;
    }
    if (p < g_base + HDR_SIZE || p >= g_end) {
        return;
    }

    m = (meta_t *)(p - HDR_SIZE);
    if (m->magic != MAGIC_ALLOC) {
        return;
    }

    cs = chunk_start_of(m);
    total = m->total;
    if (cs < (size_t)g_base || cs + total > (size_t)g_end) {
        return;
    }

    m->magic = MAGIC_FREE;

    pp = &g_free_list;
    prev = NULL;
    while (*pp) {
        if (chunk_start_of(*pp) > cs) {
            break;
        }
        prev = *pp;
        pp = &(*pp)->next;
    }

    succ = *pp;
    if (succ != NULL && chunk_start_of(succ) == cs + total) {
        total += succ->total;
        *pp = succ->next;
    }

    if (prev != NULL && chunk_start_of(prev) + prev->total == cs) {
        prev->total += total;
        prev->next = *pp;
        return;
    }

    m->total = total;
    m->next = *pp;
    *pp = m;
}

void *allocator_realloc(void *ptr, size_t new_size) {
    unsigned char *p = (unsigned char *)ptr;
    meta_t *m;
    size_t cs;
    size_t total;
    size_t old_payload;
    void *fresh;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0u) {
        allocator_free(ptr);
        return NULL;
    }
    if (g_base == NULL) {
        return NULL;
    }
    if (p < g_base + HDR_SIZE || p >= g_end) {
        return NULL;
    }

    m = (meta_t *)(p - HDR_SIZE);
    if (m->magic != MAGIC_ALLOC) {
        return NULL;
    }
    cs = chunk_start_of(m);
    total = m->total;
    old_payload = total - m->slack - HDR_SIZE;

    if (new_size <= old_payload) {
        return ptr;
    }

    {
        meta_t *next_free = fl_find_exact(cs + total);
        if (next_free != NULL && next_free->total >= new_size - old_payload) {
            fl_remove(next_free);
            m->total = total + next_free->total;
            return ptr;
        }
    }

    fresh = allocator_malloc(new_size);
    if (fresh == NULL) {
        return NULL;
    }
    memcpy(fresh, ptr, old_payload);
    allocator_free(ptr);
    return fresh;
}
