/*
 * boot.c - minimal image loader implementing the API declared in boot.h.
 *
 * The image is parsed field by field with explicit little-endian loads, so the
 * caller's buffers need not be aligned and no assumptions are made about
 * struct layout or aliasing. All validation is performed before any byte of
 * the destination region is written, so a failed load leaves it untouched.
 */

#include "boot.h"

#include <stdint.h>
#include <string.h>

static uint32_t read_le32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *img = (const unsigned char *)image;
    bl_segment seg[BL_MAX_SEGMENTS];
    uint32_t magic;
    uint32_t entry_addr;
    uint32_t nseg;
    size_t i;
    size_t j;

    if (img == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    if (len < sizeof(bl_header))
        return -BL_EINVAL;

    magic = read_le32(img + 0);
    entry_addr = read_le32(img + 4);
    nseg = read_le32(img + 8);

    if (magic != BL_MAGIC)
        return -BL_EINVAL;
    if (nseg < 1u || nseg > BL_MAX_SEGMENTS)
        return -BL_EINVAL;
    if ((size_t)nseg * sizeof(bl_segment) > len - sizeof(bl_header))
        return -BL_EINVAL;

    for (i = 0; i < nseg; i++) {
        const unsigned char *p = img + sizeof(bl_header) + i * sizeof(bl_segment);
        seg[i].offset = read_le32(p + 0);
        seg[i].vaddr  = read_le32(p + 4);
        seg[i].filesz = read_le32(p + 8);
        seg[i].memsz  = read_le32(p + 12);
    }

    /* Structural validity: a segment cannot copy more bytes than it owns
       and must never shrink its memory image. */
    for (i = 0; i < nseg; i++) {
        if (seg[i].filesz > seg[i].memsz)
            return -BL_EINVAL;
    }

    /* Every referenced byte range must lie inside its backing buffer. */
    for (i = 0; i < nseg; i++) {
        if ((uint64_t)seg[i].offset + (uint64_t)seg[i].filesz > (uint64_t)len)
            return -BL_EFAULT;
        if ((uint64_t)seg[i].vaddr + (uint64_t)seg[i].memsz > (uint64_t)memsz)
            return -BL_EFAULT;
    }

    /* Segments must not occupy overlapping destination memory. A segment with
       a zero-sized footprint occupies nothing and therefore cannot overlap. */
    for (i = 0; i < nseg; i++) {
        if (seg[i].memsz == 0)
            continue;
        for (j = i + 1; j < nseg; j++) {
            if (seg[j].memsz == 0)
                continue;
            if ((uint64_t)seg[i].vaddr < (uint64_t)seg[j].vaddr + (uint64_t)seg[j].memsz &&
                (uint64_t)seg[j].vaddr < (uint64_t)seg[i].vaddr + (uint64_t)seg[i].memsz)
                return -BL_EOVERLAP;
        }
    }

    /* The entry address must lie inside one of the loaded segments. */
    {
        int inside = 0;
        for (i = 0; i < nseg; i++) {
            if ((uint64_t)entry_addr >= (uint64_t)seg[i].vaddr &&
                (uint64_t)entry_addr < (uint64_t)seg[i].vaddr + (uint64_t)seg[i].memsz) {
                inside = 1;
                break;
            }
        }
        if (!inside)
            return -BL_EBADENTRY;
    }

    /* Validation is complete; only now may the destination be touched. */
    for (i = 0; i < nseg; i++) {
        unsigned char *dst = mem + seg[i].vaddr;
        const unsigned char *src = img + seg[i].offset;
        size_t file_bytes = (size_t)seg[i].filesz;
        size_t total_bytes = (size_t)seg[i].memsz;

        if (file_bytes != 0)
            memmove(dst, src, file_bytes);
        if (total_bytes > file_bytes)
            memset(dst + file_bytes, 0, total_bytes - file_bytes);
    }

    *entry = entry_addr;
    return 0;
}
