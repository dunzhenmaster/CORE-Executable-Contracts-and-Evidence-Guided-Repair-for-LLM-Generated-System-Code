#include "allocator.h"
#include <stdio.h>
#include <string.h>
static unsigned char pool[1 << 20];
int main(void) {
    allocator_init(pool, sizeof(pool));
    void *p = allocator_malloc(64);
    printf("p=%p\n", p);
    if (!p) return 1;
    memset(p, 0x5A, 64);
    void *q = allocator_realloc(p, 128);
    printf("q=%p\n", q);
    if (!q) return 1;
    void *r = allocator_realloc(q, 32);
    printf("r=%p (==q? %d)\n", r, r == q);
    if (!r) return 1;
    void *plain = allocator_malloc(64);
    printf("plain malloc(64) after shrink = %p\n", plain);
    void *s = allocator_realloc(NULL, 64);
    printf("realloc(NULL,64) = %s\n", s ? "OK" : "NULL");
    void *s2 = allocator_malloc(1024);
    printf("malloc(1024) = %p\n", s2);
    return 0;
}
