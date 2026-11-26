#include "boot.h"

#include <string.h>

/*
 * Implementation notes:
 *  - Every structural and range check is completed before the destination
 *    memory is touched, so a rejected image leaves `mem` byte-for-byte intact.
 *  - Header and segment descriptors are copied into local structs with
 *    memcpy, which avoids alignment and strict-aliasing concerns on the
 *    caller's byte buffer (all fields are naturally sized uint32_t, so the
 *    struct layouts carry no padding).
 *  - All end arithmetic is done in uint64_t so 32-bit field sums cannot
 *    wrap and smuggle an out-of-range segment past the bounds checks.
 */
int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    bl_header h;
    bl_segment seg[BL_MAX_SEGMENTS];
    size_t table_end;
    size_t i, j;

    if (image == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    /* The header itself must be fully present. */
    if (len < sizeof(bl_header))
        return -BL_EINVAL;

    memcpy(&h, image, sizeof(h));

    if (h.magic != BL_MAGIC)
        return -BL_EINVAL;
    if (h.nseg < 1u || h.nseg > (uint32_t)BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    /* The whole segment table must fit inside the image. */
    table_end = sizeof(bl_header) +
                (size_t)h.nseg * sizeof(bl_segment);
    if (table_end > len)
        return -BL_EFAULT;

    memcpy(seg, (const unsigned char *)image + sizeof(bl_header),
           (size_t)h.nseg * sizeof(bl_segment));

    /* Per-segment descriptor sanity and image/memory range checks. */
    for (i = 0; i < (size_t)h.nseg; i++) {
        uint64_t img_end = (uint64_t)seg[i].offset + seg[i].filesz;
        uint64_t mem_end = (uint64_t)seg[i].vaddr + seg[i].memsz;

        if (seg[i].filesz > seg[i].memsz)
            return -BL_EINVAL;
        if (img_end > (uint64_t)len)
            return -BL_EFAULT;
        if (mem_end > (uint64_t)memsz)
            return -BL_EFAULT;
    }

    /* Memory ranges of any two segments must not intersect (half-open). */
    for (i = 0; i < (size_t)h.nseg; i++) {
        for (j = i + 1; j < (size_t)h.nseg; j++) {
            uint64_t a0 = seg[i].vaddr;
            uint64_t a1 = a0 + seg[i].memsz;
            uint64_t b0 = seg[j].vaddr;
            uint64_t b1 = b0 + seg[j].memsz;

            if (a0 < b1 && b0 < a1)
                return -BL_EOVERLAP;
        }
    }

    /* Entry must lie inside one of the loaded memory ranges. */
    for (i = 0; i < (size_t)h.nseg; i++) {
        if ((uint64_t)h.entry >= (uint64_t)seg[i].vaddr &&
            (uint64_t)h.entry - (uint64_t)seg[i].vaddr
                < (uint64_t)seg[i].memsz) {
            break;
        }
    }
    if (i == (size_t)h.nseg)
        return -BL_EBADENTRY;

    /* All checks passed: only now may the destination be modified. */
    for (i = 0; i < (size_t)h.nseg; i++) {
        memcpy(mem + seg[i].vaddr,
               (const unsigned char *)image + seg[i].offset,
               seg[i].filesz);
        if (seg[i].memsz > seg[i].filesz) {
            memset(mem + seg[i].vaddr + seg[i].filesz, 0,
                   (size_t)seg[i].memsz - seg[i].filesz);
        }
    }

    *entry = h.entry;
    return 0;
}
