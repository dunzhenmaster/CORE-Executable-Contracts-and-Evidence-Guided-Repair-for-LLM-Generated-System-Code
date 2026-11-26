#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../task/allocator.h"

#define POOL_BYTES (8u << 20)
#define MAX_LIVE 8192

static unsigned char pool[POOL_BYTES];
static char last_fail[256];

typedef struct {
    void *ptr;
    size_t size;
    unsigned char tag;
} LiveBlock;

static LiveBlock live[MAX_LIVE];
static size_t live_count = 0;

static unsigned rng_state = 0x12345678u;
static unsigned rng_next(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

static void reset_live(void) { live_count = 0; }

static int fail(const char *msg) {
    snprintf(last_fail, sizeof(last_fail), "%s", msg);
    return 0;
}

static int add_live(void *ptr, size_t size) {
    if (live_count >= MAX_LIVE) return fail("live registry overflow");
    unsigned char tag = (unsigned char)(0x21 + (live_count % 94));
    memset(ptr, tag, size);
    live[live_count].ptr = ptr;
    live[live_count].size = size;
    live[live_count].tag = tag;
    live_count++;
    return 1;
}

static int ranges_overlap(uintptr_t a, size_t asz, uintptr_t b, size_t bsz) {
    return a < b + bsz && b < a + asz;
}

static int check_no_overlap(void) {
    for (size_t i = 0; i < live_count; i++) {
        uintptr_t a = (uintptr_t)live[i].ptr;
        size_t asz = live[i].size;
        for (size_t j = i + 1; j < live_count; j++) {
            uintptr_t b = (uintptr_t)live[j].ptr;
            size_t bsz = live[j].size;
            if (ranges_overlap(a, asz, b, bsz)) return fail("overlapping usable ranges");
        }
    }
    return 1;
}

static int verify_content(void) {
    for (size_t i = 0; i < live_count; i++) {
        unsigned char *p = (unsigned char *)live[i].ptr;
        for (size_t k = 0; k < live[i].size; k++) {
            if (p[k] != live[i].tag) return fail("live block content corrupted");
        }
    }
    return 1;
}

static int test_alignment(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();
    size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 4096};
    for (size_t ai = 0; ai < sizeof(aligns) / sizeof(aligns[0]); ai++) {
        size_t alignment = aligns[ai];
        for (size_t size = 1; size <= 257; size += 3) {
            void *p = allocator_aligned_alloc(alignment, size);
            if (!p) return fail("aligned_alloc returned NULL");
            if ((uintptr_t)p % alignment != 0) return fail("aligned_alloc misaligned pointer");
            if (!add_live(p, size)) return 0;
        }
    }
    size_t bad[] = {3, 5, 6, 12, 20, 24};
    for (size_t bi = 0; bi < sizeof(bad) / sizeof(bad[0]); bi++) {
        if (allocator_aligned_alloc(bad[bi], 64) != NULL) return fail("invalid alignment should return NULL");
    }
    return check_no_overlap();
}

static int test_overlap_and_content(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();
    for (int step = 0; step < 300; step++) {
        unsigned op = rng_next() % 4;
        if (live_count >= MAX_LIVE) op = 2;
        if (live_count == 0 || op <= 1) {
            size_t size = 1 + (rng_next() % 128);
            void *p = allocator_malloc(size);
            if (!p) continue;
            if (!add_live(p, size)) return 0;
        } else if (op == 2) {
            size_t idx = rng_next() % live_count;
            allocator_free(live[idx].ptr);
            live[idx] = live[--live_count];
        } else {
            size_t idx = rng_next() % live_count;
            size_t old_size = live[idx].size;
            size_t new_size = 1 + (rng_next() % 256);
            unsigned char old_tag = live[idx].tag;
            void *np = allocator_realloc(live[idx].ptr, new_size);
            if (!np) continue;
            size_t keep = old_size < new_size ? old_size : new_size;
            for (size_t k = 0; k < keep; k++) {
                if (((unsigned char *)np)[k] != old_tag) return fail("realloc lost preserved bytes");
            }
            live[idx].ptr = np;
            live[idx].size = new_size;
            live[idx].tag = old_tag;
            memset(np, old_tag, new_size);
        }
        if (!check_no_overlap()) return 0;
        if ((step % 5) == 0 && !verify_content()) return 0;
    }
    return verify_content();
}

static int test_realloc_semantics(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();

    void *p = allocator_malloc(64);
    if (!p) return fail("malloc failed");
    memset(p, 0x5A, 64);

    void *q = allocator_realloc(p, 128);
    if (!q) return fail("realloc grow failed");
    for (int i = 0; i < 64; i++) if (((unsigned char *)q)[i] != 0x5A) return fail("realloc grow lost bytes");

    void *r = allocator_realloc(q, 32);
    if (!r) return fail("realloc shrink failed");
    for (int i = 0; i < 32; i++) if (((unsigned char *)r)[i] != 0x5A) return fail("realloc shrink lost bytes");

    void *s = allocator_realloc(NULL, 64);
    if (!s) return fail("realloc(NULL, n) failed");
    if (allocator_realloc(s, 0) != NULL) return fail("realloc(p, 0) should return NULL");

    void *t = allocator_malloc(64);
    if (!t) return fail("malloc failed");
    memset(t, 0x3C, 64);
    if (allocator_realloc(t, POOL_BYTES) != NULL) return fail("OOM realloc should fail");
    for (int i = 0; i < 64; i++) if (((unsigned char *)t)[i] != 0x3C) return fail("OOM realloc corrupted original block");

    return 1;
}

static int test_free_and_coalesce(void) {
    allocator_init(pool, 256 * 1024);
    reset_live();

    size_t chunk = 64 * 1024;
    void *a = allocator_malloc(chunk);
    void *b = allocator_malloc(chunk);
    void *c = allocator_malloc(chunk);
    if (!a || !b || !c) return fail("basic large allocations failed");

    allocator_free(b);
    allocator_free(c);
    void *d = allocator_malloc(chunk * 2 - 1024);
    if (!d) return fail("adjacent freed blocks were not coalesced");

    allocator_free(d);
    allocator_free(a);
    void *e = allocator_malloc(chunk * 3 - 2048);
    if (!e) return fail("full coalescing after freeing all failed");

    return 1;
}

static int test_oom_and_reuse(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();

    void *ptrs[10000];
    size_t n = 0;
    for (; n < 10000; n++) {
        void *p = allocator_malloc(1024);
        if (!p) break;
        ptrs[n] = p;
    }
    if (n == 0) return fail("no allocations succeeded");
    if (allocator_malloc(POOL_BYTES) != NULL) return fail("oversized allocation did not fail at OOM");

    for (size_t i = 0; i < n / 2; i++) allocator_free(ptrs[i]);
    if (allocator_malloc(1024) == NULL) return fail("allocator unusable after freeing memory");

    return 1;
}

static int test_aligned_lifecycle(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();

    size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 4096};
    for (int step = 0; step < 500; step++) {
        unsigned op = rng_next() % 4;
        if (live_count >= MAX_LIVE) op = 2;

        if (live_count == 0 || op == 0) {
            size_t size = 1 + (rng_next() % 256);
            void *p = (rng_next() & 1)
                          ? allocator_aligned_alloc(aligns[rng_next() % 9], size)
                          : allocator_malloc(size);
            if (!p) continue;
            if (!add_live(p, size)) return 0;
        } else if (op == 1) {
            size_t idx = rng_next() % live_count;
            allocator_free(live[idx].ptr);
            live[idx] = live[--live_count];
        } else if (op == 2) {
            size_t idx = rng_next() % live_count;
            size_t old_size = live[idx].size;
            size_t new_size = 1 + (rng_next() % 512);
            unsigned char old_tag = live[idx].tag;
            void *np = allocator_realloc(live[idx].ptr, new_size);
            if (!np) continue;

            size_t keep = old_size < new_size ? old_size : new_size;
            for (size_t k = 0; k < keep; k++) {
                if (((unsigned char *)np)[k] != old_tag) return fail("aligned lifecycle: realloc lost bytes");
            }
            live[idx].ptr = np;
            live[idx].size = new_size;
            live[idx].tag = old_tag;
            memset(np, old_tag, new_size);
        } else {
            size_t size = 1 + (rng_next() % 64);
            void *p = allocator_aligned_alloc(aligns[rng_next() % 9], size);
            if (p) allocator_free(p);
        }

        if (!check_no_overlap()) return 0;
        if ((step % 5) == 0 && !verify_content()) return 0;
    }
    return verify_content();
}

static int test_edge_cases(void) {
    allocator_init(pool, sizeof(pool));
    reset_live();

    if (allocator_malloc(0) != NULL) return fail("malloc(0) should return NULL");
    if (allocator_aligned_alloc(16, 0) != NULL) return fail("aligned_alloc(16, 0) should return NULL");
    if (allocator_aligned_alloc(0, 64) != NULL) return fail("aligned_alloc(0, 64) should return NULL");
    if (allocator_realloc(NULL, 0) != NULL) return fail("realloc(NULL, 0) should return NULL");

    void *p = allocator_malloc(64);
    if (!p) return fail("malloc(64) failed");
    if (allocator_realloc(p, 0) != NULL) return fail("realloc(p, 0) should return NULL");
    return 1;
}

int main(int argc, char **argv) {
    if (argc > 1) {
        unsigned seed = (unsigned)strtoul(argv[1], 0, 0);
        if (seed != 0) rng_state = seed;
    }

    struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        {"alignment", test_alignment},
        {"overlap_and_content", test_overlap_and_content},
        {"realloc_semantics", test_realloc_semantics},
        {"free_and_coalesce", test_free_and_coalesce},
        {"oom_and_reuse", test_oom_and_reuse},
        {"aligned_lifecycle", test_aligned_lifecycle},
        {"edge_cases", test_edge_cases},
    };

    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (tests[i].fn()) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s: %s\n", tests[i].name, last_fail[0] ? last_fail : "unknown");
            failed++;
        }
    }

    if (failed) {
        printf("%d HIDDEN TEST(S) FAILED\n", failed);
        return 1;
    }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
