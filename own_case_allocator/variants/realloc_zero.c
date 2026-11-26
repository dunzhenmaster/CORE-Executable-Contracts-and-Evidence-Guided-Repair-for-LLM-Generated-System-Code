#include "../task/allocator.h"
#include <stdint.h>
#include <string.h>

typedef struct { size_t size; size_t free; void *r; void *backptr; } H;
typedef struct { size_t size; } F;
#define HS sizeof(H)
#define FS sizeof(F)
#define MIN (HS + FS + 1)

static H *g;
static size_t gs;

static size_t up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
static int ok(size_t a) { return a && !(a & (a - 1)) && (a % sizeof(void *) == 0); }
static H *nx(H *h) { return (H *)((char *)h + h->size); }
static H *pv(H *h) { F *f = (F *)((char *)h - FS); return (H *)((char *)h - f->size); }
static void ft(H *h) { ((F *)((char *)h + h->size - FS))->size = h->size; }
static int ih(H *h) { return (uintptr_t)h >= (uintptr_t)g && (uintptr_t)h + HS <= (uintptr_t)g + gs; }

static H *carve(H *h, size_t t) {
    size_t r = h->size - t;
    if (r >= MIN) { H *s = (H *)((char *)h + t); s->size = r; s->free = 1; ft(s); h->size = t; }
    h->free = 0; h->backptr = h; ft(h); return h;
}

static void *alloc(size_t t) {
    H *e = (H *)((char *)g + gs);
    H *h = g;
    while ((uintptr_t)h < (uintptr_t)e) { if (h->free && h->size >= t) return (char *)carve(h, t) + HS; h = nx(h); }
    return 0;
}

void allocator_init(void *p, size_t n) {
    g = (H *)up((uintptr_t)p, 16);
    gs = n - ((uintptr_t)g - (uintptr_t)p);
    g->size = gs; g->free = 1; g->backptr = g; ft(g);
}

void *allocator_malloc(size_t s) { if (!s) return 0; return alloc(up(HS + s + FS, 16)); }

void *allocator_aligned_alloc(size_t a, size_t s) {
    if (!s || !ok(a)) return 0;
    if (a <= 16) return allocator_malloc(s);
    void *b = allocator_malloc(s + a + HS);
    if (!b) return 0;
    H *h = (H *)((char *)b - HS);
    void *ap = (void *)up((uintptr_t)b, a);
    *(H **)((char *)ap - sizeof(void *)) = h;
    return ap;
}

void allocator_free(void *ptr) {
    if (!ptr) return;
    H *h = *(H **)((char *)ptr - sizeof(void *));
    h->free = 1;
    ft(h);
    H *n = nx(h);
    if (ih(n) && n->free) { h->size += n->size; ft(h); }
    if ((uintptr_t)h > (uintptr_t)g) { H *p = pv(h); if (p->free) { p->size += h->size; ft(p); } }
}

void *allocator_realloc(void *ptr, size_t ns) {
    if (!ptr) return allocator_malloc(ns);
    if (!ns) return ptr;
    H *h = *(H **)((char *)ptr - sizeof(void *));
    size_t os = h->size - HS - FS;
    if (ns <= os) return ptr;
    void *np = allocator_malloc(ns);
    if (!np) return 0;
    memcpy(np, ptr, os);
    allocator_free(ptr);
    return np;
}
