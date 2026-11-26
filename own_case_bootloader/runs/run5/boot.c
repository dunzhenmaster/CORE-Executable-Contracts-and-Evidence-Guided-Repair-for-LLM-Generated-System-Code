#include "boot.h"

#include <string.h>

#define BL_HDR_BYTES 12u
#define BL_SEG_BYTES 16u

/* Little-endian reader: no alignment or host-endianness assumptions. */
static uint32_t rd32le(const unsigned char *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* True if [start, start + size) lies inside a region of `limit` bytes. */
static int range_fits(uint32_t start, uint32_t size, size_t limit)
{
    uint64_t end = (uint64_t)start + (uint64_t)size;
    return end <= (uint64_t)limit;
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *img = (const unsigned char *)image;
    bl_segment seg[BL_MAX_SEGMENTS];
    uint32_t magic, load_entry, nseg, i, j;
    size_t table_end;

    if (image == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    if (len < (size_t)BL_HDR_BYTES)
        return -BL_EINVAL;

    magic = rd32le(img);
    load_entry = rd32le(img + 4);
    nseg = rd32le(img + 8);

    if (magic != BL_MAGIC)
        return -BL_EINVAL;
    if (nseg < 1u || nseg > (uint32_t)BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    table_end = (size_t)BL_HDR_BYTES + (size_t)nseg * (size_t)BL_SEG_BYTES;
    if (len < table_end)
        return -BL_EINVAL;

    /* Decode and validate every descriptor before touching memory. */
    for (i = 0; i < nseg; i++) {
        const unsigned char *p =
            img + (size_t)BL_HDR_BYTES + (size_t)i * (size_t)BL_SEG_BYTES;

        seg[i].offset = rd32le(p);
        seg[i].vaddr = rd32le(p + 4);
        seg[i].filesz = rd32le(p + 8);
        seg[i].memsz = rd32le(p + 12);

        if (seg[i].filesz > seg[i].memsz)
            return -BL_EINVAL;
        if (!range_fits(seg[i].offset, seg[i].filesz, len))
            return -BL_EFAULT;
        if (!range_fits(seg[i].vaddr, seg[i].memsz, memsz))
            return -BL_EFAULT;
    }

    /* Reject overlapping memory footprints (empty segments occupy nothing). */
    for (i = 0; i < nseg; i++) {
        uint64_t a0, a1;

        if (seg[i].memsz == 0u)
            continue;
        a0 = (uint64_t)seg[i].vaddr;
        a1 = a0 + (uint64_t)seg[i].memsz;

        for (j = i + 1; j < nseg; j++) {
            uint64_t b0, b1;

            if (seg[j].memsz == 0u)
                continue;
            b0 = (uint64_t)seg[j].vaddr;
            b1 = b0 + (uint64_t)seg[j].memsz;

            if (a0 < b1 && b0 < a1)
                return -BL_EOVERLAP;
        }
    }

    /* Entry must fall inside some segment's occupied memory (file + BSS). */
    {
        int inside = 0;

        for (i = 0; i < nseg; i++) {
            uint64_t a0 = (uint64_t)seg[i].vaddr;
            uint64_t a1 = a0 + (uint64_t)seg[i].memsz;

            if ((uint64_t)load_entry >= a0 && (uint64_t)load_entry < a1) {
                inside = 1;
                break;
            }
        }
        if (!inside)
            return -BL_EBADENTRY;
    }

    for (i = 0; i < nseg; i++) {
        if (seg[i].filesz != 0u)
            memmove(mem + seg[i].vaddr, img + seg[i].offset,
                    (size_t)seg[i].filesz);
        if (seg[i].memsz > seg[i].filesz)
            memset(mem + seg[i].vaddr + seg[i].filesz, 0,
                   (size_t)(seg[i].memsz - seg[i].filesz));
    }

    *entry = load_entry;
    return 0;
}
