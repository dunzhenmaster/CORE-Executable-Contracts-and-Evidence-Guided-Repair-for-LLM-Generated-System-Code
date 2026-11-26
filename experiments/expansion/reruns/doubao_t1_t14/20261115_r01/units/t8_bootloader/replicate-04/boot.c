#include "boot.h"

#include <string.h>

#define BL_HEADER_SIZE   12u
#define BL_SEGMENT_SIZE  16u

/* Read a little-endian 32-bit value. memcpy keeps this safe even if the
 * caller's image buffer is not aligned for uint32_t access. */
static uint32_t rd32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    if (image == NULL || mem == NULL || entry == NULL)
        return -BL_EINVAL;

    const unsigned char *img = (const unsigned char *)image;

    /* Header must be fully present. */
    if (len < BL_HEADER_SIZE)
        return -BL_EINVAL;

    const uint32_t magic = rd32(img + 0);
    const uint32_t ent   = rd32(img + 4);
    const uint32_t nseg  = rd32(img + 8);

    if (magic != BL_MAGIC)
        return -BL_EINVAL;
    if (nseg < 1u || nseg > BL_MAX_SEGMENTS)
        return -BL_EINVAL;

    /* The whole segment table must fit inside the image. */
    const size_t table_end =
        (size_t)BL_HEADER_SIZE + (size_t)nseg * BL_SEGMENT_SIZE;
    if (table_end > len)
        return -BL_EINVAL;

    struct seg {
        uint32_t offset;
        uint32_t vaddr;
        uint32_t filesz;
        uint32_t memsz;
    } segs[BL_MAX_SEGMENTS];

    /* Phase 1: parse and validate every descriptor without touching mem,
     * so a failure leaves the destination completely unmodified. */
    for (uint32_t i = 0; i < nseg; i++) {
        const unsigned char *d =
            img + BL_HEADER_SIZE + (size_t)i * BL_SEGMENT_SIZE;

        const uint32_t offset = rd32(d + 0);
        const uint32_t vaddr  = rd32(d + 4);
        const uint32_t filesz = rd32(d + 8);
        const uint32_t msize  = rd32(d + 12);

        /* memsz must cover the file bytes; anything else is malformed. */
        if (msize < filesz)
            return -BL_EINVAL;

        /* File range [offset, offset+filesz) must lie inside the image.
         * uint64 arithmetic makes 32-bit wrap impossible. */
        const uint64_t img_end = (uint64_t)offset + (uint64_t)filesz;
        if (img_end > (uint64_t)len)
            return -BL_EFAULT;

        /* Memory range [vaddr, vaddr+memsz) must lie inside the region. */
        const uint64_t mem_end = (uint64_t)vaddr + (uint64_t)msize;
        if (mem_end > (uint64_t)memsz)
            return -BL_EFAULT;

        segs[i].offset = offset;
        segs[i].vaddr  = vaddr;
        segs[i].filesz = filesz;
        segs[i].memsz  = msize;
    }

    /* Phase 2: pairwise overlap check on destination ranges. Touching at an
     * endpoint (one segment ends where the next begins) is not an overlap. */
    for (uint32_t i = 0; i < nseg; i++) {
        const uint64_t a_start = segs[i].vaddr;
        const uint64_t a_end   = a_start + segs[i].memsz;
        for (uint32_t j = i + 1; j < nseg; j++) {
            const uint64_t b_start = segs[j].vaddr;
            const uint64_t b_end   = b_start + segs[j].memsz;
            if (a_start < b_end && b_start < a_end)
                return -BL_EOVERLAP;
        }
    }

    /* Phase 3: entry must fall inside some loaded segment's memory
     * footprint [vaddr, vaddr+memsz), BSS included. */
    int entry_ok = 0;
    for (uint32_t i = 0; i < nseg; i++) {
        const uint64_t start = segs[i].vaddr;
        const uint64_t end   = start + segs[i].memsz;
        if ((uint64_t)ent >= start && (uint64_t)ent < end) {
            entry_ok = 1;
            break;
        }
    }
    if (!entry_ok)
        return -BL_EBADENTRY;

    /* All validation passed: only now may the destination be modified. */
    for (uint32_t i = 0; i < nseg; i++) {
        if (segs[i].filesz != 0u) {
            memcpy(mem + segs[i].vaddr,
                   img + segs[i].offset,
                   segs[i].filesz);
        }
        const uint32_t bss = segs[i].memsz - segs[i].filesz;
        if (bss != 0u) {
            memset(mem + segs[i].vaddr + segs[i].filesz, 0, bss);
        }
    }

    *entry = ent;
    return 0;
}
