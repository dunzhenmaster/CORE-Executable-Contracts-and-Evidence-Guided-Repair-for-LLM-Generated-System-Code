/* Controller-written reproducer for T1 contract obligations (not the hidden
 * suite). Prints observed vs expected values before/after each call so a crash
 * leaves a replayable prefix. */
#include <stdio.h>
#include "allocator.h"

static unsigned char pool[1 << 20];

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    allocator_init(pool, sizeof pool);

    void *z = allocator_malloc(0);
    printf("malloc(0) = %p (expected NULL; clause 2)\n", z);

    void *rz = allocator_realloc(NULL, 0);
    printf("realloc(NULL, 0) = %p (expected NULL; clause 6 with clause 2)\n", rz);

    void *a6 = allocator_aligned_alloc(6, 64);
    printf("aligned_alloc(6, 64) = %p (expected NULL; clause 3: 6 is not a power of two)\n", a6);

    void *a4 = allocator_aligned_alloc(4, 64);
    printf("aligned_alloc(4, 64) = %p (expected NULL; clause 3: 4 < sizeof(void*))\n", a4);

    void *a16 = allocator_aligned_alloc(16, 64);
    printf("aligned_alloc(16, 64) = %p (expected non-NULL for a valid request)\n", a16);

    void *p = allocator_malloc(64);
    void *n = allocator_realloc(p, 0);
    printf("realloc(ptr, 0) = %p (expected NULL; clause 6)\n", n);

    /* Coalescing: three adjacent 64 KiB chunks, all freed, then one 190 KiB
     * request. The pool is 1 MiB, so the only reason to fail is missing merge. */
    allocator_init(pool, sizeof pool);
    void *c1 = allocator_malloc(64 * 1024);
    void *c2 = allocator_malloc(64 * 1024);
    void *c3 = allocator_malloc(64 * 1024);
    printf("coalesce setup: c1=%p c2=%p c3=%p (all expected non-NULL)\n", c1, c2, c3);
    if (c1 && c2 && c3) {
        allocator_free(c1);
        allocator_free(c2);
        allocator_free(c3);
        void *big = allocator_malloc(190 * 1024);
        printf("coalesced 190 KiB = %p (expected non-NULL; clause 8)\n", big);
    }

    printf("CERT_DONE\n");
    return 0;
}
