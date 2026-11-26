#include "boot.h"

/*
 * Minimal image loader. All multi-byte image fields are decoded explicitly
 * as little-endian from raw bytes, so the loader is independent of host
 * alignment and endianness and never performs an unaligned access.
 *
 * Validation of the whole image (header, every segment range, pairwise
 * overlaps, entry address) completes before any byte of the destination
 * region is touched, so a failed load leaves `mem` unmodified.
 */

#define BL_HEADER_SIZE   12u
#define BL_SEGMENT_SIZE  16u

static uint32_t rd_u32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *img;
    uint32_t magic, ent, nseg;
    uint32_t seg_off[BL_MAX_SEGMENTS];
    uint32_t seg_vaddr[BL_MAX_SEGMENTS];
    uint32_t seg_filesz[BL_MAX_SEGMENTS];
    uint32_t seg_memsz[BL_MAX_SEGMENTS];
    size_t table_bytes;
    uint32_t i, j;

    /* Argument validation. */
    if (image == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    img = (const unsigned char *)image;

    /* Header must be fully present. */
    if (len < BL_HEADER_SIZE)
        return -BL_EINVAL;

    magic = rd_u32(img + 0);
    ent   = rd_u32(img + 4);
    nseg  = rd_u32(img + 8);

    if (magic != BL_MAGIC)
        return -BL_EINVAL;
    if (nseg < 1u || nseg > BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    /* Segment table must be fully present in the image. */
    table_bytes = (size_t)nseg * BL_SEGMENT_SIZE;
    if (len - BL_HEADER_SIZE < table_bytes)
        return -BL_EINVAL;

    /* Decode every descriptor and validate its ranges. */
    for (i = 0; i < nseg; i++) {
        const unsigned char *d = img + BL_HEADER_SIZE +
                                 (size_t)i * BL_SEGMENT_SIZE;
        uint64_t img_end, mem_end;

        seg_off[i]    = rd_u32(d + 0);
        seg_vaddr[i]  = rd_u32(d + 4);
        seg_filesz[i] = rd_u32(d + 8);
        seg_memsz[i]  = rd_u32(d + 12);

        /* BSS tail cannot be negative: memsz must cover filesz. */
        if (seg_memsz[i] < seg_filesz[i])
            return -BL_EINVAL;

        /* File bytes [offset, offset + filesz) must lie in the image. */
        img_end = (uint64_t)seg_off[i] + (uint64_t)seg_filesz[i];
        if (img_end > (uint64_t)len)
            return -BL_EFAULT;

        /* Memory bytes [vaddr, vaddr + memsz) must lie in the region. */
        mem_end = (uint64_t)seg_vaddr[i] + (uint64_t)seg_memsz[i];
        if (mem_end > (uint64_t)memsz)
            return -BL_EFAULT;
    }

    /* Pairwise overlap check on destination ranges. */
    for (i = 0; i < nseg; i++) {
        for (j = i + 1; j < nseg; j++) {
            uint64_t a_start = seg_vaddr[i];
            uint64_t a_end   = a_start + seg_memsz[i];
            uint64_t b_start = seg_vaddr[j];
            uint64_t b_end   = b_start + seg_memsz[j];

            if (a_start < b_end && b_start < a_end)
                return -BL_EOVERLAP;
        }
    }

    /* Entry must fall inside a loaded segment's memory footprint. */
    for (i = 0; i < nseg; i++) {
        uint64_t e = (uint64_t)ent;
        uint64_t start = seg_vaddr[i];
        uint64_t end   = start + seg_memsz[i];

        if (e >= start && e < end)
            break;
    }
    if (i == nseg)
        return -BL_EBADENTRY;

    /* All checks passed: only now may the destination be modified. */
    for (i = 0; i < nseg; i++) {
        unsigned char *dst = mem + seg_vaddr[i];
        uint32_t f = seg_filesz[i];
        uint32_t m = seg_memsz[i];

        if (f > 0u) {
            const unsigned char *src = img + seg_off[i];
            for (uint32_t k = 0; k < f; k++)
                dst[k] = src[k];
        }
        for (uint32_t k = f; k < m; k++)
            dst[k] = 0u;
    }

    *entry = ent;
    return 0;
}
