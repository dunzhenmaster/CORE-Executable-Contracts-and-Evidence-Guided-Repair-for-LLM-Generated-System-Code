/* Certificate probe for the doubao T1 artifacts (controller-written, not the
 * hidden suite). Prints the observed value for each contract clause the
 * artifacts are known to violate, before any long randomized sequence. */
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

    printf("CERT_DONE\n");
    return 0;
}
