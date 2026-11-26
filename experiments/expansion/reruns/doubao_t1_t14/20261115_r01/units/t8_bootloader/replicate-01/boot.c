#include "boot.h"

#include <string.h>

/*
 * Minimal image loader.
 *
 * The image is treated as an untrusted byte buffer: the header and every
 * segment descriptor are copied out with memcpy() into local, properly
 * aligned structs, so the loader never relies on the alignment or effective
 * type of the caller's buffer. All validation happens before any byte of the
 * destination region is written, so a rejected image leaves mem[] untouched.
 *
 * Bounds tests use the "limit - start" form so the arithmetic cannot wrap
 * even when size_t is 32 bits wide.
 */
int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    bl_header hdr;
    bl_segment seg[BL_MAX_SEGMENTS];
    size_t table_end;
    size_t i, j;

    /* ---- argument and header validation ---- */
    if (image == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    if (len < sizeof(bl_header))
        return -BL_EINVAL;

    memcpy(&hdr, image, sizeof(hdr));

    if (hdr.magic != BL_MAGIC)
        return -BL_EINVAL;

    if (hdr.nseg < 1u || hdr.nseg > (uint32_t)BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    table_end = sizeof(bl_header) +
                (size_t)hdr.nseg * sizeof(bl_segment);
    if (table_end > len)
        return -BL_EINVAL;            /* truncated segment table */

    /* ---- copy and validate every descriptor up front ---- */
    for (i = 0; i < hdr.nseg; i++) {
        const unsigned char *dp =
            (const unsigned char *)image + sizeof(bl_header) +
            i * sizeof(bl_segment);

        memcpy(&seg[i], dp, sizeof(seg[i]));

        if (seg[i].filesz > seg[i].memsz)
            return -BL_EINVAL;        /* malformed descriptor */

        /* file bytes [offset, offset + filesz) must be inside the image */
        if ((size_t)seg[i].offset > len ||
            (size_t)seg[i].filesz > len - (size_t)seg[i].offset)
            return -BL_EFAULT;

        /* destination [vaddr, vaddr + memsz) must be inside the region */
        if ((size_t)seg[i].vaddr > memsz ||
            (size_t)seg[i].memsz > memsz - (size_t)seg[i].vaddr)
            return -BL_EFAULT;
    }

    /* ---- pairwise memory overlap check ---- */
    for (i = 0; i < hdr.nseg; i++) {
        for (j = i + 1; j < hdr.nseg; j++) {
            size_t a_start = (size_t)seg[i].vaddr;
            size_t a_end   = a_start + (size_t)seg[i].memsz;
            size_t b_start = (size_t)seg[j].vaddr;
            size_t b_end   = b_start + (size_t)seg[j].memsz;

            if (a_start < b_end && b_start < a_end)
                return -BL_EOVERLAP;
        }
    }

    /* ---- entry must lie inside one of the loaded segments ---- */
    for (i = 0; i < hdr.nseg; i++) {
        if (hdr.entry >= seg[i].vaddr &&
            (hdr.entry - seg[i].vaddr) < seg[i].memsz)
            break;
    }
    if (i == hdr.nseg)
        return -BL_EBADENTRY;

    /* ---- all checks passed: copy file bytes, zero the BSS tails ---- */
    for (i = 0; i < hdr.nseg; i++) {
        memcpy(mem + seg[i].vaddr,
               (const unsigned char *)image + seg[i].offset,
               seg[i].filesz);
        if (seg[i].memsz > seg[i].filesz) {
            memset(mem + seg[i].vaddr + seg[i].filesz, 0,
                   (size_t)seg[i].memsz - (size_t)seg[i].filesz);
        }
    }

    *entry = hdr.entry;
    return 0;
}
