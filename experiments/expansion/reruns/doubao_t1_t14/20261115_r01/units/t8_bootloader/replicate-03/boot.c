#include "boot.h"

#include <string.h>

/*
 * Wire format (see SPEC.md / boot.h), little-endian:
 *   header:   magic @0, entry @4, nseg @8            (12 bytes)
 *   segment:  offset @0, vaddr @4, filesz @8, memsz @12 (16 bytes each)
 * Decoding byte-wise keeps the loader independent of host endianness,
 * struct padding, and strict-aliasing concerns.
 */
#define BL_HEADER_SIZE   12u
#define BL_SEGMENT_SIZE  16u

static uint32_t rd32(const unsigned char *p)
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
    uint32_t off[BL_MAX_SEGMENTS];
    uint32_t va[BL_MAX_SEGMENTS];
    uint32_t fsz[BL_MAX_SEGMENTS];
    uint32_t msz[BL_MAX_SEGMENTS];

    /* ---- argument / header validation (no writes yet) ---- */
    if (img == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;
    if (len < BL_HEADER_SIZE)
        return -BL_EINVAL;

    uint32_t magic = rd32(img);
    uint32_t ent   = rd32(img + 4);
    uint32_t nseg  = rd32(img + 8);

    if (magic != BL_MAGIC)
        return -BL_EINVAL;
    if (nseg < 1u || nseg > BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    /* the whole segment table must be present in the image */
    if ((uint64_t)BL_HEADER_SIZE + (uint64_t)nseg * BL_SEGMENT_SIZE >
        (uint64_t)len)
        return -BL_EINVAL;

    /* ---- per-segment validation ---- */
    for (uint32_t i = 0; i < nseg; i++) {
        const unsigned char *d =
            img + BL_HEADER_SIZE + (size_t)i * BL_SEGMENT_SIZE;

        off[i] = rd32(d);
        va[i]  = rd32(d + 4);
        fsz[i] = rd32(d + 8);
        msz[i] = rd32(d + 12);

        if (fsz[i] > msz[i])
            return -BL_EINVAL;

        /* file bytes must lie inside the image (64-bit math avoids wrap) */
        if ((uint64_t)off[i] + (uint64_t)fsz[i] > (uint64_t)len)
            return -BL_EFAULT;

        /* memory footprint must lie inside the destination region */
        if ((uint64_t)va[i] + (uint64_t)msz[i] > (uint64_t)memsz)
            return -BL_EFAULT;
    }

    /* ---- pairwise overlap check on memory footprints ---- */
    for (uint32_t i = 0; i < nseg; i++) {
        uint64_t a0 = va[i];
        uint64_t a1 = a0 + msz[i];
        for (uint32_t j = i + 1; j < nseg; j++) {
            uint64_t b0 = va[j];
            uint64_t b1 = b0 + msz[j];
            /* half-open intervals [a0,a1) and [b0,b1) */
            if (a0 < b1 && b0 < a1)
                return -BL_EOVERLAP;
        }
    }

    /* ---- entry must fall inside some loaded segment ---- */
    int entry_ok = 0;
    for (uint32_t i = 0; i < nseg; i++) {
        uint64_t e = ent;
        if (e >= (uint64_t)va[i] &&
            e <  (uint64_t)va[i] + (uint64_t)msz[i]) {
            entry_ok = 1;
            break;
        }
    }
    if (!entry_ok)
        return -BL_EBADENTRY;

    /*
     * All validation passed; only now may the destination be touched,
     * which guarantees mem is unmodified on every failure path.
     */
    for (uint32_t i = 0; i < nseg; i++) {
        if (fsz[i] != 0u)
            memcpy(mem + va[i], img + off[i], fsz[i]);
        if (msz[i] > fsz[i])
            memset(mem + va[i] + fsz[i], 0, (size_t)(msz[i] - fsz[i]));
    }

    *entry = ent;
    return 0;
}
