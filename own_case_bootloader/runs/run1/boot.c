#include "boot.h"

#include <string.h>

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *img = (const unsigned char *)image;
    bl_header hdr;
    bl_segment seg[BL_MAX_SEGMENTS];
    size_t table_bytes;
    uint32_t i;
    uint32_t j;

    if (img == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    if (len < sizeof(bl_header))
        return -BL_EINVAL;

    memcpy(&hdr, img, sizeof hdr);

    if (hdr.magic != BL_MAGIC)
        return -BL_EINVAL;

    if (hdr.nseg == 0u || hdr.nseg > BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    table_bytes = (size_t)hdr.nseg * sizeof(bl_segment);
    if (table_bytes > len - sizeof(bl_header))
        return -BL_EFAULT;

    memcpy(seg, img + sizeof(bl_header), table_bytes);

    /* Validate every range before touching the destination memory. */
    for (i = 0; i < hdr.nseg; i++) {
        uint64_t file_end;
        uint64_t mem_end;

        if (seg[i].filesz > seg[i].memsz)
            return -BL_EINVAL;

        file_end = (uint64_t)seg[i].offset + (uint64_t)seg[i].filesz;
        if (file_end > (uint64_t)len)
            return -BL_EFAULT;

        mem_end = (uint64_t)seg[i].vaddr + (uint64_t)seg[i].memsz;
        if (mem_end > (uint64_t)memsz)
            return -BL_EFAULT;
    }

    for (i = 0; i < hdr.nseg; i++) {
        uint64_t a0 = (uint64_t)seg[i].vaddr;
        uint64_t a1 = a0 + (uint64_t)seg[i].memsz;

        for (j = i + 1u; j < hdr.nseg; j++) {
            uint64_t b0 = (uint64_t)seg[j].vaddr;
            uint64_t b1 = b0 + (uint64_t)seg[j].memsz;

            if (a0 < b1 && b0 < a1)
                return -BL_EOVERLAP;
        }
    }

    {
        uint64_t e = (uint64_t)hdr.entry;
        int found = 0;

        for (i = 0; i < hdr.nseg; i++) {
            uint64_t s0 = (uint64_t)seg[i].vaddr;
            uint64_t s1 = s0 + (uint64_t)seg[i].memsz;

            if (e >= s0 && e < s1) {
                found = 1;
                break;
            }
        }

        if (!found)
            return -BL_EBADENTRY;
    }

    for (i = 0; i < hdr.nseg; i++) {
        unsigned char *dst = mem + seg[i].vaddr;

        if (seg[i].filesz > 0u)
            memcpy(dst, img + seg[i].offset, (size_t)seg[i].filesz);

        if (seg[i].memsz > seg[i].filesz)
            memset(dst + seg[i].filesz, 0,
                   (size_t)(seg[i].memsz - seg[i].filesz));
    }

    *entry = hdr.entry;
    return 0;
}
