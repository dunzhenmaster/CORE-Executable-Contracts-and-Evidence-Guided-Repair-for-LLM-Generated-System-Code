#include "boot.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Read a little-endian 32-bit field without assuming alignment. */
static uint32_t bl_read_u32le(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *base = (const unsigned char *)image;
    bl_segment segs[BL_MAX_SEGMENTS];
    uint32_t entry_addr;
    uint32_t count;
    size_t table_size;
    size_t i;

    if (image == NULL || mem == NULL || entry == NULL) {
        return -BL_EINVAL;
    }
    if (len < sizeof(bl_header)) {
        return -BL_EINVAL;
    }

    if (bl_read_u32le(base + 0) != BL_MAGIC) {
        return -BL_EINVAL;
    }
    entry_addr = bl_read_u32le(base + 4);
    count = bl_read_u32le(base + 8);

    if (count == 0 || count > BL_MAX_SEGMENTS) {
        return -BL_EINVAL;
    }

    table_size = sizeof(bl_header) + (size_t)count * sizeof(bl_segment);
    if (table_size > len) {
        return -BL_EINVAL;
    }

    /* Read and validate every descriptor before touching the destination. */
    for (i = 0; i < (size_t)count; i++) {
        const unsigned char *p =
            base + sizeof(bl_header) + i * sizeof(bl_segment);
        bl_segment *s = &segs[i];

        s->offset = bl_read_u32le(p + 0);
        s->vaddr  = bl_read_u32le(p + 4);
        s->filesz = bl_read_u32le(p + 8);
        s->memsz  = bl_read_u32le(p + 12);

        if (s->filesz > s->memsz) {
            return -BL_EINVAL;
        }
        if ((uint64_t)s->offset + (uint64_t)s->filesz > (uint64_t)len) {
            return -BL_EFAULT;
        }
        if ((uint64_t)s->vaddr + (uint64_t)s->memsz > (uint64_t)memsz) {
            return -BL_EFAULT;
        }
    }

    /* No two non-empty destination ranges may intersect. */
    for (i = 0; i < (size_t)count; i++) {
        size_t j;

        if (segs[i].memsz == 0) {
            continue;
        }
        for (j = i + 1; j < (size_t)count; j++) {
            uint64_t a0, a1, b0, b1;

            if (segs[j].memsz == 0) {
                continue;
            }
            a0 = (uint64_t)segs[i].vaddr;
            a1 = a0 + (uint64_t)segs[i].memsz;
            b0 = (uint64_t)segs[j].vaddr;
            b1 = b0 + (uint64_t)segs[j].memsz;
            if (a0 < b1 && b0 < a1) {
                return -BL_EOVERLAP;
            }
        }
    }

    {
        int found = 0;

        for (i = 0; i < (size_t)count; i++) {
            uint64_t start = (uint64_t)segs[i].vaddr;
            uint64_t end = start + (uint64_t)segs[i].memsz;

            if ((uint64_t)entry_addr >= start && (uint64_t)entry_addr < end) {
                found = 1;
            }
        }
        if (!found) {
            return -BL_EBADENTRY;
        }
    }

    /* All checks passed: load the image into the destination region. */
    for (i = 0; i < (size_t)count; i++) {
        if (segs[i].filesz != 0) {
            memcpy(mem + segs[i].vaddr, base + segs[i].offset,
                   (size_t)segs[i].filesz);
        }
        if (segs[i].memsz > segs[i].filesz) {
            memset(mem + segs[i].vaddr + segs[i].filesz, 0,
                   (size_t)(segs[i].memsz - segs[i].filesz));
        }
    }

    *entry = entry_addr;
    return 0;
}
