#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "allocator.h"

static unsigned char pool[1 << 20]; /* 1 MiB */

int main(void) {
    allocator_init(pool, sizeof(pool));

    void *a = allocator_malloc(64);
    if (!a) { fprintf(stderr, "FAIL: malloc(64) returned NULL\n"); return 1; }
    memset(a, 0xAB, 64);

    void *b = allocator_malloc(128);
    if (!b) { fprintf(stderr, "FAIL: malloc(128) returned NULL\n"); return 1; }

    void *c = allocator_aligned_alloc(16, 64);
    if (!c) { fprintf(stderr, "FAIL: aligned_alloc(16, 64) returned NULL\n"); return 1; }
    if ((uintptr_t)c % 16 != 0) { fprintf(stderr, "FAIL: aligned_alloc misaligned\n"); return 1; }

    void *d = allocator_realloc(a, 256);
    if (!d) { fprintf(stderr, "FAIL: realloc grow returned NULL\n"); return 1; }
    if (((unsigned char *)d)[0] != 0xAB) { fprintf(stderr, "FAIL: realloc lost content\n"); return 1; }

    allocator_free(b);
    allocator_free(c);
    allocator_free(d);

    void *huge = allocator_malloc(sizeof(pool) * 2);
    if (huge != NULL) { fprintf(stderr, "FAIL: oversized alloc should return NULL\n"); return 1; }

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
