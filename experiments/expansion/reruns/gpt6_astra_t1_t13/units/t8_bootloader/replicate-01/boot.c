#include "boot.h"

#include <string.h>

/* Decode the wire format without imposing alignment or host byte order. */
static uint32_t bl_read_u32(const unsigned char *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *bytes = image;
    bl_segment segments[BL_MAX_SEGMENTS];
    uint32_t count, entry_value;
    uint32_t i, j;
    int entry_found = 0;

    if (image == NULL || mem == NULL || entry == NULL || len < 12u)
        return -BL_EINVAL;
    if (bl_read_u32(bytes) != BL_MAGIC)
        return -BL_EINVAL;

    entry_value = bl_read_u32(bytes + 4);
    count = bl_read_u32(bytes + 8);
    if (count == 0 || count > BL_MAX_SEGMENTS)
        return -BL_EINVAL;
    if (len < 12u + (size_t)count * 16u)
        return -BL_EINVAL;

    /* Snapshot all metadata and validate everything before changing memory. */
    for (i = 0; i < count; ++i) {
        const unsigned char *p = bytes + 12u + (size_t)i * 16u;
        bl_segment *s = &segments[i];

        s->offset = bl_read_u32(p);
        s->vaddr = bl_read_u32(p + 4);
        s->filesz = bl_read_u32(p + 8);
        s->memsz = bl_read_u32(p + 12);
        if (s->filesz > s->memsz)
            return -BL_EINVAL;
        if (s->offset > len || s->filesz > len - s->offset)
            return -BL_EFAULT;
        if (s->vaddr > memsz || s->memsz > memsz - s->vaddr)
            return -BL_EFAULT;
    }

    for (i = 0; i < count; ++i) {
        const bl_segment *a = &segments[i];

        if (a->memsz == 0)
            continue;
        for (j = 0; j < i; ++j) {
            const bl_segment *b = &segments[j];
            if (b->memsz == 0)
                continue;
            /* Subtraction also handles ranges whose end exceeds UINT32_MAX. */
            if (a->vaddr <= b->vaddr) {
                if (b->vaddr - a->vaddr < a->memsz)
                    return -BL_EOVERLAP;
            } else if (a->vaddr - b->vaddr < b->memsz) {
                return -BL_EOVERLAP;
            }
        }
        if (entry_value >= a->vaddr
                && entry_value - a->vaddr < a->memsz)
            entry_found = 1;
    }
    if (!entry_found)
        return -BL_EBADENTRY;

    for (i = 0; i < count; ++i) {
        const bl_segment *s = &segments[i];
        if (s->filesz != 0)
            memmove(mem + (size_t)s->vaddr, bytes + (size_t)s->offset,
                    (size_t)s->filesz);
        if (s->memsz > s->filesz)
            memset(mem + (size_t)s->vaddr + (size_t)s->filesz, 0,
                   (size_t)(s->memsz - s->filesz));
    }
    *entry = entry_value;
    return 0;
}
