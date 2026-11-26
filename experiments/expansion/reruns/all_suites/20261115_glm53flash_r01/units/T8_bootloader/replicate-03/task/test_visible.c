#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot.h"

static unsigned char image[128];
static unsigned char mem[256];

int main(void) {
    bl_header *h = (bl_header *)image;
    bl_segment *s = (bl_segment *)(image + sizeof(bl_header));
    uint32_t entry = 0;

    memset(image, 0, sizeof(image));
    memset(mem, 0xCC, sizeof(mem));

    h->magic = BL_MAGIC;
    h->entry = 0x20;
    h->nseg = 2;

    s[0].offset = 64;
    s[0].vaddr = 0x20;
    s[0].filesz = 5;
    s[0].memsz = 5;
    memcpy(image + 64, "HELLO", 5);

    s[1].offset = 72;
    s[1].vaddr = 0x30;
    s[1].filesz = 2;
    s[1].memsz = 6;
    memcpy(image + 72, "OK", 2);

    if (bl_load(image, sizeof(image), mem, sizeof(mem), &entry) != 0) {
        fprintf(stderr, "FAIL: bl_load rejected a valid image\n");
        return 1;
    }
    if (entry != 0x20) {
        fprintf(stderr, "FAIL: wrong entry %u\n", entry);
        return 1;
    }
    if (memcmp(mem + 0x20, "HELLO", 5) != 0) {
        fprintf(stderr, "FAIL: segment data not copied\n");
        return 1;
    }
    if (memcmp(mem + 0x30, "OK", 2) != 0) {
        fprintf(stderr, "FAIL: second segment data not copied\n");
        return 1;
    }
    for (int i = 0; i < 4; i++) {
        if (mem[0x32 + i] != 0) {
            fprintf(stderr, "FAIL: BSS tail not zeroed\n");
            return 1;
        }
    }
    if (mem[0x10] != 0xCC || mem[0x40] != 0xCC) {
        fprintf(stderr, "FAIL: memory outside segments was modified\n");
        return 1;
    }

    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
