/*
 * Per-check edge probe for the fixed-pool allocator task (T1).
 *
 * harness/test_hidden.c stops a test at its first failing check (codebook v1.5
 * R11), so a fault masked behind an earlier one stays invisible. This probe
 * walks the rules of harness/requirements.md one check at a time and never stops
 * early: every line is printed as PASS/FAIL <check>. Checks whose prerequisite
 * could not be established are guarded by need(), so one failed allocation does
 * not cascade into unexplained noise. Cheap argument checks are printed first so
 * that a crash inside a later check cannot hide them. Every line is flushed, so a
 * crash cannot take the results printed before it with it when stdout is a pipe:
 * a crash belongs to the check that follows the last printed line.
 *
 * Build (from this directory):
 *   gcc -std=c11 -O1 -g -I../task probe_edges.c ../runs/run1/allocator.c -o /tmp/probe
 *
 * Prints one "PASS <check>" / "FAIL <check>" line per check.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "allocator.h"

#define POOL_BYTES (8u << 20)
#define SMALL_POOL (256u << 10)
#define MAX_LIVE 8192

static _Alignas(64) unsigned char g_pool[POOL_BYTES];

typedef struct {
    unsigned char *ptr;
    size_t size;
    unsigned char tag;
} LiveBlock;

static LiveBlock g_live[MAX_LIVE];
static int g_nlive;
static int g_bad; /* checks whose prerequisite failed */

/* Flush every line: a crash-class fault (the dominant T1 family) must not take
   the checks printed before it with it when stdout is a pipe. */
#define CHECK(name, cond)                      \
    do {                                       \
        printf("%s %s\n", (cond) ? "PASS" : "FAIL", name); \
        fflush(stdout);                        \
    } while (0)

static int need(int cond) {
    if (!cond) g_bad++;
    return cond;
}

static int in_pool(const void *p, size_t pool_bytes) {
    uintptr_t a = (uintptr_t)p;
    uintptr_t base = (uintptr_t)g_pool;
    return p != NULL && a >= base && a < base + pool_bytes;
}

static void reset_live(void) { g_nlive = 0; }

/* Register a live block and stamp it with a per-block pattern. */
static int add_live(void *p, size_t size) {
    if (p == NULL || g_nlive >= MAX_LIVE) return 0;
    unsigned char tag = (unsigned char)(0x21 + (g_nlive % 94));
    memset(p, tag, size);
    g_live[g_nlive].ptr = (unsigned char *)p;
    g_live[g_nlive].size = size;
    g_live[g_nlive].tag = tag;
    g_nlive++;
    return 1;
}

static int live_intact(void) {
    for (int i = 0; i < g_nlive; i++) {
        for (size_t k = 0; k < g_live[i].size; k++) {
            if (g_live[i].ptr[k] != g_live[i].tag) return 0;
        }
    }
    return 1;
}

static int block_intact(const void *p, size_t size, unsigned char tag) {
    const unsigned char *b = (const unsigned char *)p;
    for (size_t k = 0; k < size; k++) {
        if (b[k] != tag) return 0;
    }
    return 1;
}

static int no_overlap(void) {
    for (int i = 0; i < g_nlive; i++) {
        for (int j = i + 1; j < g_nlive; j++) {
            uintptr_t a = (uintptr_t)g_live[i].ptr;
            uintptr_t b = (uintptr_t)g_live[j].ptr;
            uintptr_t ae = a + g_live[i].size;
            uintptr_t be = b + g_live[j].size;
            if (a < be && b < ae) return 0;
        }
    }
    return 1;
}

int main(void) {
    void *p;
    int ok;

    /* ---- rule 2/3/6: invalid arguments (cheap; printed before anything that
       can corrupt the heap) ---- */
    allocator_init(g_pool, POOL_BYTES);
    CHECK("malloc_zero_returns_null", allocator_malloc(0) == NULL);
    CHECK("aligned_alloc_zero_size_returns_null", allocator_aligned_alloc(16, 0) == NULL);
    CHECK("aligned_alloc_zero_alignment_returns_null", allocator_aligned_alloc(0, 64) == NULL);
    CHECK("realloc_null_zero_returns_null", allocator_realloc(NULL, 0) == NULL);

    /* non-powers-of-two, and multiples of 8 that are not powers of two */
    {
        size_t bad[] = {3, 5, 6, 12, 20, 24, 40, 48, 96, 100};
        int all_null = 1;
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            if (allocator_aligned_alloc(bad[i], 64) != NULL) all_null = 0;
        }
        CHECK("aligned_alloc_invalid_alignment_returns_null", all_null);
    }

    /* rule 5: free(NULL) is a no-op and does not disturb live blocks */
    allocator_init(g_pool, POOL_BYTES);
    reset_live();
    p = allocator_malloc(64);
    if (p) memset(p, 0x5A, 64);
    allocator_free(NULL);
    CHECK("free_null_is_noop", need(p != NULL) && block_intact(p, 64, 0x5A));

    /* rule 2/3: requests larger than the whole pool must fail */
    allocator_init(g_pool, POOL_BYTES);
    CHECK("malloc_oversized_returns_null", allocator_malloc(POOL_BYTES) == NULL);
    CHECK("aligned_alloc_oversized_returns_null", allocator_aligned_alloc(64, POOL_BYTES) == NULL);

    /* rule 2: minimum alignment of malloc is sizeof(void*) */
    {
        size_t sizes[] = {1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17,
                          31, 32, 33, 63, 64, 65, 127, 128, 255, 256, 257};
        int aligned = 1;
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
            void *q = allocator_malloc(sizes[i]);
            if (q == NULL || ((uintptr_t)q % sizeof(void *)) != 0) aligned = 0;
        }
        CHECK("malloc_returns_at_least_pointer_aligned", aligned);
    }

    /* rule 3: aligned_alloc honours every documented alignment, not just 16 */
    {
        size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 4096, 8192};
        size_t sizes[] = {1, 7, 64, 100, 255, 1000};
        int aligned = 1;
        for (size_t ai = 0; ai < sizeof(aligns) / sizeof(aligns[0]); ai++) {
            for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
                void *q = allocator_aligned_alloc(aligns[ai], sizes[si]);
                if (q == NULL || ((uintptr_t)q % aligns[ai]) != 0) aligned = 0;
            }
        }
        CHECK("aligned_alloc_honours_every_alignment", aligned);
    }

    /* rule 1: bookkeeping stays inside the caller's pool (no system allocator) */
    allocator_init(g_pool, POOL_BYTES);
    p = allocator_malloc(4096);
    CHECK("malloc_result_inside_pool", need(p != NULL) && in_pool(p, POOL_BYTES));
    {
        void *q = allocator_aligned_alloc(1024, 100);
        CHECK("aligned_alloc_result_inside_pool", need(q != NULL) && in_pool(q, POOL_BYTES));
    }
    {
        void *q = allocator_realloc(NULL, 100);
        CHECK("realloc_null_result_inside_pool", need(q != NULL) && in_pool(q, POOL_BYTES));
    }

    /* rule 1: init resets state — a second init hands back the whole pool */
    allocator_init(g_pool, SMALL_POOL);
    {
        void *first = allocator_malloc(128u << 10);
        allocator_init(g_pool, SMALL_POOL);
        void *again = allocator_malloc(SMALL_POOL - 4096);
        CHECK("reinit_makes_pool_available_again", need(first != NULL) && again != NULL);
    }

    /* rule 8: freed space is reusable. The pool holds only one 200 KiB block at
       a time, so the second request succeeds only if the first was released. */
    allocator_init(g_pool, SMALL_POOL);
    {
        void *f1 = allocator_malloc(200u << 10);
        allocator_free(f1);
        void *f2 = allocator_malloc(200u << 10);
        CHECK("free_makes_space_reusable", need(f1 != NULL) && f2 != NULL);
    }

    /* rule 6: realloc(NULL, n) behaves like malloc(n) */
    allocator_init(g_pool, POOL_BYTES);
    {
        void *r = allocator_realloc(NULL, 100);
        if (r) memset(r, 0x66, 100);
        CHECK("realloc_null_behaves_like_malloc", need(r != NULL) && block_intact(r, 100, 0x66));
    }

    /* rule 6: grow and shrink preserve the first min(old, new) bytes */
    allocator_init(g_pool, POOL_BYTES);
    {
        void *a = allocator_malloc(64);
        if (a) memset(a, 0x5A, 64);
        void *b = a ? allocator_realloc(a, 128) : NULL;
        CHECK("realloc_grow_preserves_prefix", need(b != NULL) && block_intact(b, 64, 0x5A));
        void *c = b ? allocator_realloc(b, 32) : NULL;
        CHECK("realloc_shrink_preserves_prefix", need(c != NULL) && block_intact(c, 32, 0x5A));
    }

    /* rule 6: realloc of a highly aligned block preserves bytes (blind spot of
       the hidden suite: it only reallocs a 64-byte malloc block) */
    allocator_init(g_pool, POOL_BYTES);
    {
        void *a = allocator_aligned_alloc(4096, 100);
        if (a) memset(a, 0x77, 100);
        void *b = a ? allocator_realloc(a, 300) : NULL;
        CHECK("realloc_of_aligned_block_preserves_bytes", need(b != NULL) && block_intact(b, 100, 0x77));
    }

    /* rule 6: realloc(p, 0) frees p. The pool holds one 200 KiB block at a
       time, so the follow-up allocation shows whether the block came back. */
    allocator_init(g_pool, SMALL_POOL);
    {
        void *a = allocator_malloc(200u << 10);
        int ret_null = need(a != NULL) && allocator_realloc(a, 0) == NULL;
        CHECK("realloc_zero_returns_null", ret_null);
        void *b = allocator_malloc(200u << 10);
        CHECK("realloc_zero_frees_the_block", need(ret_null) && b != NULL);
    }

    /* rule 6/7: a failed realloc returns NULL and leaves the block unchanged */
    allocator_init(g_pool, POOL_BYTES);
    {
        void *a = allocator_malloc(64);
        if (a) memset(a, 0x3C, 64);
        void *b = a ? allocator_realloc(a, POOL_BYTES) : (void *)1;
        int failed = need(a != NULL) && b == NULL;
        CHECK("realloc_oom_returns_null", failed);
        CHECK("realloc_oom_preserves_block", need(failed) && block_intact(a, 64, 0x3C));
    }

    /* rule 8/2: an in-place grow must not swallow the rest of the pool
       (the P008 defect: subsequent satisfiable requests start failing). The
       follow-up request is small enough to fit on one side of the live block
       even if an implementation placed that block in the middle of the pool. */
    allocator_init(g_pool, SMALL_POOL);
    {
        void *a = allocator_malloc(4096);
        if (a) memset(a, 0x11, 4096);
        void *b = a ? allocator_realloc(a, 8192) : NULL;
        int grew = need(b != NULL);
        CHECK("realloc_grow_preserves_bytes", grew && block_intact(b, 4096, 0x11));
        void *c = allocator_malloc(100u << 10);
        CHECK("realloc_grow_keeps_rest_of_pool_usable", need(grew) && c != NULL);
    }

    /* rule 7: OOM returns NULL and corrupts no live block */
    allocator_init(g_pool, POOL_BYTES);
    reset_live();
    while (g_nlive < MAX_LIVE) {
        void *q = allocator_malloc(1024);
        if (q == NULL) break;
        if (!add_live(q, 1024)) break;
    }
    CHECK("fill_produced_live_blocks", g_nlive > 0);
    CHECK("oom_returns_null", allocator_malloc(POOL_BYTES) == NULL);
    CHECK("oom_leaves_live_blocks_intact", live_intact());

    /* rule 4: usable ranges never overlap, and writes do not bleed across
       blocks (guards against header/payload overlap) */
    allocator_init(g_pool, POOL_BYTES);
    reset_live();
    ok = 1;
    for (int i = 0; i < 64; i++) {
        size_t size = 1 + (size_t)((i * 37) % 500);
        void *q = (i % 3 == 0) ? allocator_aligned_alloc(64, size) : allocator_malloc(size);
        if (q == NULL || !add_live(q, size)) {
            ok = 0;
            break;
        }
    }
    CHECK("mixed_allocs_succeed", ok);
    CHECK("distinct_blocks_do_not_overlap", ok && no_overlap());
    CHECK("blocks_keep_their_content", ok && live_intact());

    /* rule 8: adjacent freed blocks are merged back into one larger block */
    allocator_init(g_pool, SMALL_POOL);
    {
        size_t chunk = 64u << 10;
        void *a = allocator_malloc(chunk);
        void *b = allocator_malloc(chunk);
        void *c = allocator_malloc(chunk);
        if (a) memset(a, 0x31, chunk);
        int got = need(a != NULL && b != NULL && c != NULL);
        allocator_free(b);
        allocator_free(c);
        void *d = allocator_malloc(chunk * 2 - 1024);
        CHECK("adjacent_frees_are_coalesced", got && d != NULL);
        CHECK("neighbour_survives_coalescing", got && block_intact(a, chunk, 0x31));
    }

    /* rule 8: freeing everything makes a near-pool-size request satisfiable */
    allocator_init(g_pool, SMALL_POOL);
    {
        size_t chunk = 64u << 10;
        void *a = allocator_malloc(chunk);
        void *b = allocator_malloc(chunk);
        void *c = allocator_malloc(chunk);
        int got = need(a != NULL && b != NULL && c != NULL);
        allocator_free(a);
        allocator_free(b);
        allocator_free(c);
        void *e = allocator_malloc(chunk * 3 - 2048);
        CHECK("full_coalesce_after_free_all", got && e != NULL);
    }

    /* rule 4/8: merged free space must never be handed out over a live block.
       The request exceeds the largest possible merge of the two freed blocks, so
       NULL is the only correct answer whatever the layout. */
    allocator_init(g_pool, SMALL_POOL);
    {
        size_t chunk = 64u << 10;
        void *a = allocator_malloc(chunk);
        void *b = allocator_malloc(chunk);
        void *c = allocator_malloc(chunk);
        if (b) memset(b, 0x42, chunk);
        int got = need(a != NULL && b != NULL && c != NULL);
        allocator_free(a);
        allocator_free(c);
        void *x = allocator_malloc(chunk * 3 - 2048);
        CHECK("no_allocation_through_live_block", got && x == NULL);
        CHECK("live_block_survives_both_neighbours_freed", got && block_intact(b, chunk, 0x42));
    }

    printf("probe done (%d failed prerequisite(s))\n", g_bad);
    return 0;
}
