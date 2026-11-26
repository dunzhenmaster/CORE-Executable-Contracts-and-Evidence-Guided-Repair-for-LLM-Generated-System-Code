/*
 * Untouched final audit for the allocator repair experiment (Experiment C).
 *
 * Written and sealed BEFORE any repair artifact was produced. It is never shown
 * to a repair agent. It tests the same contract as harness/requirements.md but
 * with different sizes, alignments, operation orders and seeds than the hidden
 * suite that produces the repair evidence:
 *
 *   - alignment sweep over 8..8192 and an invalid-alignment sweep 0..4095,
 *   - zero/NULL semantics that the contract states explicitly
 *     (malloc(0), realloc(NULL,0), realloc(p,0), free(NULL));
 *     aligned_alloc(_, 0) is deliberately NOT tested: the contract text does not
 *     pin it (see P014, a recorded contract dispute),
 *   - realloc preservation for normal and aligned blocks, and failed-realloc
 *     atomicity (contents and usability of the original block),
 *   - coalescing in several free orders, interior merging, and across aligned
 *     blocks,
 *   - OOM with canaries, partial free, reuse,
 *   - re-initialisation,
 *   - randomized mixed sequences with seeds 1001..1010 (the hidden suite uses
 *     the default seed and 1..200).
 *
 * Each test runs in its own fork, so a segfault cannot hide later tests.
 * Compile:  gcc -std=c11 -O1 -g -I../task audit.c <allocator.c> -o audit
 * Run:      ./audit
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "allocator.h"

#define POOL_BYTES (8u << 20)
#define MAX_LIVE 8192
#define COALESCE_POOL (512u << 10)

static unsigned char pool[POOL_BYTES];

typedef struct {
    void *ptr;
    size_t size;
    unsigned char tag;
} Live;

static Live live[MAX_LIVE];
static size_t live_count;
static char msg[256];

static unsigned rng_state;
static unsigned rng_next(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 8);
}

static int fail(const char *text) {
    snprintf(msg, sizeof(msg), "%s", text);
    return 0;
}

static int add_live(void *p, size_t size) {
    if (live_count >= MAX_LIVE) return fail("live registry overflow");
    unsigned char tag = (unsigned char)(0x40 + (live_count % 90));
    memset(p, tag, size);
    live[live_count].ptr = p;
    live[live_count].size = size;
    live[live_count].tag = tag;
    live_count++;
    return 1;
}

typedef struct { uintptr_t start, end; } Range;

static int range_cmp(const void *a, const void *b) {
    const Range *x = a, *y = b;
    if (x->start < y->start) return -1;
    if (x->start > y->start) return 1;
    return 0;
}

static int check_no_overlap(void) {
    static Range ranges[MAX_LIVE];
    if (live_count > MAX_LIVE) return fail("live registry overflow");
    for (size_t i = 0; i < live_count; i++) {
        ranges[i].start = (uintptr_t)live[i].ptr;
        ranges[i].end = ranges[i].start + live[i].size;
    }
    qsort(ranges, live_count, sizeof(Range), range_cmp);
    for (size_t i = 1; i < live_count; i++)
        if (ranges[i].start < ranges[i - 1].end)
            return fail("overlapping usable ranges");
    return 1;
}

static int check_content(void) {
    for (size_t i = 0; i < live_count; i++) {
        unsigned char *p = live[i].ptr;
        for (size_t k = 0; k < live[i].size; k++)
            if (p[k] != live[i].tag) return fail("live block content corrupted");
    }
    return 1;
}

static int test_align_valid(void) {
    allocator_init(pool, sizeof(pool));
    live_count = 0;
    size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192};
    size_t sizes[] = {1, 3, 7, 64, 100, 257};
    for (size_t ai = 0; ai < sizeof(aligns) / sizeof(aligns[0]); ai++)
        for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
            size_t a = aligns[ai], s = sizes[si];
            void *p = allocator_aligned_alloc(a, s);
            if (!p) return fail("aligned_alloc returned NULL");
            if ((uintptr_t)p % a != 0) return fail("aligned_alloc misaligned");
            if (!add_live(p, s)) return 0;
        }
    return check_no_overlap() && check_content();
}

/* Not a power of two (or zero): invalid regardless of the word-size rule. */
static int test_align_invalid_pow2(void) {
    allocator_init(pool, sizeof(pool));
    for (size_t v = 0; v <= 64; v++) {
        int pow2 = (v != 0) && ((v & (v - 1)) == 0);
        if (!pow2 && allocator_aligned_alloc(v, 32) != NULL)
            return fail("a non-power-of-two alignment was accepted");
    }
    size_t bad[] = {100, 1000, 4095};
    for (size_t i = 0; i < 3; i++)
        if (allocator_aligned_alloc(bad[i], 32) != NULL)
            return fail("a non-power-of-two alignment was accepted");
    return 1;
}

/* Power of two but smaller than sizeof(void*): invalid per contract clause 3.
 * This class is NOT in the hidden suite's bad-alignment list. */
static int test_align_invalid_word(void) {
    allocator_init(pool, sizeof(pool));
    size_t bad[] = {1, 2, 4};
    for (size_t i = 0; i < 3; i++)
        if (allocator_aligned_alloc(bad[i], 32) != NULL)
            return fail("a sub-word alignment was accepted");
    return 1;
}

static int test_zero_malloc(void) {
    allocator_init(pool, sizeof(pool));
    if (allocator_malloc(0) != NULL) return fail("malloc(0) must be NULL");
    return 1;
}

static int test_zero_realloc(void) {
    allocator_init(pool, sizeof(pool));
    if (allocator_realloc(NULL, 0) != NULL) return fail("realloc(NULL,0) must be NULL");
    void *p = allocator_malloc(32);
    if (!p) return fail("malloc(32) failed");
    if (allocator_realloc(p, 0) != NULL) return fail("realloc(p,0) must be NULL");
    void *q = allocator_malloc(32);
    if (!q) return fail("allocator unusable after realloc(p,0)");
    allocator_free(q);
    return 1;
}

static int test_free_null(void) {
    allocator_init(pool, sizeof(pool));
    allocator_free(NULL);
    void *p = allocator_malloc(32);
    if (!p) return fail("allocator unusable after free(NULL)");
    allocator_free(p);
    return 1;
}

static int test_realloc_null(void) {
    allocator_init(pool, sizeof(pool));
    void *p = allocator_realloc(NULL, 64);
    if (!p) return fail("realloc(NULL,64) must behave like malloc");
    memset(p, 0x7A, 64);
    void *q = allocator_malloc(64);
    if (!q) return fail("malloc failed after realloc(NULL,64)");
    allocator_free(q);
    allocator_free(p);
    return 1;
}

static int test_realloc_preserve(void) {
    allocator_init(pool, sizeof(pool));
    void *p = allocator_malloc(200);
    if (!p) return fail("malloc failed");
    memset(p, 0xA5, 200);
    void *q = allocator_realloc(p, 400);
    if (!q) return fail("grow failed");
    for (int i = 0; i < 200; i++) if (((unsigned char *)q)[i] != 0xA5) return fail("grow lost prefix");
    memset(q, 0xB6, 400);
    void *r = allocator_realloc(q, 100);
    if (!r) return fail("shrink failed");
    for (int i = 0; i < 100; i++) if (((unsigned char *)r)[i] != 0xB6) return fail("shrink lost prefix");
    void *s = allocator_aligned_alloc(64, 300);
    if (!s) return fail("aligned_alloc failed");
    memset(s, 0xC7, 300);
    void *t = allocator_realloc(s, 600);
    if (!t) return fail("aligned grow failed");
    for (int i = 0; i < 300; i++) if (((unsigned char *)t)[i] != 0xC7) return fail("aligned grow lost prefix");
    allocator_free(t);
    allocator_free(r);
    return 1;
}

static int test_realloc_atomic(void) {
    allocator_init(pool, sizeof(pool));
    void *p = allocator_malloc(128);
    if (!p) return fail("malloc failed");
    memset(p, 0x5C, 128);
    if (allocator_realloc(p, sizeof(pool)) != NULL) return fail("OOM realloc succeeded");
    for (int i = 0; i < 128; i++) if (((unsigned char *)p)[i] != 0x5C) return fail("OOM realloc corrupted the original");
    memset(p, 0x5D, 128);
    if (allocator_realloc(p, (size_t)1 << 30) != NULL) return fail("huge realloc succeeded");
    for (int i = 0; i < 128; i++) if (((unsigned char *)p)[i] != 0x5D) return fail("huge realloc corrupted the original");
    allocator_free(p);
    void *a = allocator_aligned_alloc(256, 128);
    if (!a) return fail("aligned_alloc failed");
    memset(a, 0x6E, 128);
    if (allocator_realloc(a, (size_t)1 << 30) != NULL) return fail("huge aligned realloc succeeded");
    for (int i = 0; i < 128; i++) if (((unsigned char *)a)[i] != 0x6E) return fail("aligned OOM realloc corrupted the original");
    allocator_free(a);
    return 1;
}

static int test_coalesce_orders(void) {
    size_t chunk = 64 * 1024;
    size_t request = chunk * 2 - 4096;

    allocator_init(pool, COALESCE_POOL);
    void *a = allocator_malloc(chunk), *b = allocator_malloc(chunk), *c = allocator_malloc(chunk);
    if (!a || !b || !c) return fail("basic allocations failed");
    allocator_free(b); allocator_free(c);
    if (!allocator_malloc(request)) return fail("no coalesce when freeing b then c");

    allocator_init(pool, COALESCE_POOL);
    a = allocator_malloc(chunk); b = allocator_malloc(chunk); c = allocator_malloc(chunk);
    if (!a || !b || !c) return fail("basic allocations failed (2)");
    allocator_free(a); allocator_free(b);
    if (!allocator_malloc(request)) return fail("no coalesce when freeing a then b");

    allocator_init(pool, COALESCE_POOL);
    a = allocator_malloc(chunk); b = allocator_malloc(chunk); c = allocator_malloc(chunk);
    if (!a || !b || !c) return fail("basic allocations failed (3)");
    allocator_free(c); allocator_free(b); allocator_free(a);
    if (!allocator_malloc(chunk * 3 - 8192)) return fail("no full coalesce in reverse order");

    allocator_init(pool, COALESCE_POOL);
    a = allocator_malloc(chunk); b = allocator_malloc(chunk);
    c = allocator_malloc(chunk); void *d = allocator_malloc(chunk);
    if (!a || !b || !c || !d) return fail("basic allocations failed (4)");
    allocator_free(b); allocator_free(c);
    if (!allocator_malloc(chunk * 2 - 4096)) return fail("no interior coalesce");
    return 1;
}

static int test_coalesce_aligned(void) {
    allocator_init(pool, COALESCE_POOL);
    void *a = allocator_aligned_alloc(64, 48 * 1024);
    void *b = allocator_aligned_alloc(64, 48 * 1024);
    void *c = allocator_aligned_alloc(64, 48 * 1024);
    if (!a || !b || !c) return fail("aligned allocations failed");
    allocator_free(b); allocator_free(c);
    if (!allocator_malloc(90 * 1024)) return fail("freed aligned blocks did not coalesce");
    return 1;
}

static int test_oom_canary(void) {
    allocator_init(pool, 256 * 1024);
    void *ptrs[2000];
    size_t sizes[2000], n = 0;
    for (; n < 2000; n++) {
        size_t s = 64 + (n % 7) * 32;
        void *p = allocator_malloc(s);
        if (!p) break;
        memset(p, (int)(0x30 + (n % 50)), s);
        ptrs[n] = p; sizes[n] = s;
    }
    if (n == 0) return fail("no allocation succeeded");
    if (allocator_malloc(256 * 1024) != NULL) return fail("oversized allocation succeeded at OOM");
    for (size_t i = 0; i < n; i++) {
        unsigned char *p = ptrs[i];
        for (size_t k = 0; k < sizes[i]; k++)
            if (p[k] != (unsigned char)(0x30 + (i % 50))) return fail("OOM corrupted a live block");
    }
    for (size_t i = 0; i < n; i += 3) allocator_free(ptrs[i]);
    if (!allocator_malloc(128)) return fail("allocator unusable after partial free");
    for (size_t i = 0; i < n; i++) {
        if (i % 3 == 0) continue;
        unsigned char *p = ptrs[i];
        for (size_t k = 0; k < sizes[i]; k++)
            if (p[k] != (unsigned char)(0x30 + (i % 50))) return fail("partial free corrupted a live block");
    }
    return 1;
}

static int test_init_reset(void) {
    allocator_init(pool, sizeof(pool));
    void *p = allocator_malloc(1024);
    if (!p) return fail("malloc failed");
    memset(p, 0x77, 1024);
    allocator_init(pool, sizeof(pool));
    void *q = allocator_malloc(1024);
    if (!q) return fail("allocator unusable after re-init");
    memset(q, 0x78, 1024);
    if (!allocator_malloc(2048)) return fail("allocation after re-init failed");
    return 1;
}

static int run_random(unsigned seed) {
    allocator_init(pool, sizeof(pool));
    live_count = 0;
    rng_state = seed;
    size_t aligns[] = {8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192};
    for (int step = 0; step < 250; step++) {
        unsigned op = rng_next() % 5;
        if (live_count == 0 || op <= 1) {
            size_t s = 1 + rng_next() % 1024;
            int use_aligned = (int)(rng_next() & 1);
            size_t align = aligns[rng_next() % 11];
            void *p = use_aligned ? allocator_aligned_alloc(align, s)
                                  : allocator_malloc(s);
            if (!p) continue;
            if (use_aligned && ((uintptr_t)p % align) != 0)
                return fail("misaligned usable pointer");
            if (!add_live(p, s)) return 0;
        } else if (op == 2) {
            size_t i = rng_next() % live_count;
            allocator_free(live[i].ptr);
            live[i] = live[--live_count];
        } else if (op == 3) {
            size_t i = rng_next() % live_count;
            size_t old = live[i].size, ns = 1 + rng_next() % 4096;
            unsigned char tag = live[i].tag;
            void *np = allocator_realloc(live[i].ptr, ns);
            if (!np) continue;
            size_t keep = old < ns ? old : ns;
            for (size_t k = 0; k < keep; k++)
                if (((unsigned char *)np)[k] != tag) return fail("realloc lost preserved bytes");
            live[i].ptr = np; live[i].size = ns; live[i].tag = tag;
            memset(np, tag, ns);
        } else {
            size_t i = rng_next() % live_count;
            size_t old = live[i].size, ns = 1 + rng_next() % 64;
            unsigned char tag = live[i].tag;
            void *np = allocator_realloc(live[i].ptr, ns);
            if (!np) continue;
            size_t keep = old < ns ? old : ns;
            for (size_t k = 0; k < keep; k++)
                if (((unsigned char *)np)[k] != tag) return fail("shrink lost preserved bytes");
            allocator_free(np);
            live[i] = live[--live_count];
        }
        if (!check_no_overlap()) return 0;
        if (step % 4 == 0 && !check_content()) return 0;
    }
    return check_content();
}

static int test_random_1001(void) { return run_random(1001); }
static int test_random_1002(void) { return run_random(1002); }
static int test_random_1003(void) { return run_random(1003); }
static int test_random_1007(void) { return run_random(1007); }
static int test_random_1009(void) { return run_random(1009); }

typedef struct {
    const char *name;
    int (*fn)(void);
} Test;

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    Test tests[] = {
        {"align_valid", test_align_valid},
        {"align_invalid_pow2", test_align_invalid_pow2},
        {"align_invalid_word", test_align_invalid_word},
        {"zero_malloc", test_zero_malloc},
        {"zero_realloc", test_zero_realloc},
        {"free_null", test_free_null},
        {"realloc_null", test_realloc_null},
        {"realloc_preserve", test_realloc_preserve},
        {"realloc_atomic", test_realloc_atomic},
        {"coalesce_orders", test_coalesce_orders},
        {"coalesce_aligned", test_coalesce_aligned},
        {"oom_canary", test_oom_canary},
        {"init_reset", test_init_reset},
        {"random_1001", test_random_1001},
        {"random_1002", test_random_1002},
        {"random_1003", test_random_1003},
        {"random_1007", test_random_1007},
        {"random_1009", test_random_1009},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        msg[0] = '\0';
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            int ok = tests[i].fn();
            if (!ok) printf("AUDIT_FAIL %s: %s\n", tests[i].name, msg[0] ? msg : "unknown");
            fflush(stdout);
            _exit(ok ? 0 : 1);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (WIFSIGNALED(status)) {
            printf("[FAIL] %s: signal %d\n", tests[i].name, WTERMSIG(status));
            failed++;
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            printf("[PASS] %s\n", tests[i].name);
        } else {
            printf("[FAIL] %s\n", tests[i].name);
            failed++;
        }
    }
    if (failed) {
        printf("%d AUDIT TEST(S) FAILED\n", failed);
        return 1;
    }
    printf("ALL AUDIT TESTS PASSED\n");
    return 0;
}
