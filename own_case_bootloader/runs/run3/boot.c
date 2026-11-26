#include "boot.h"

#include <stdint.h>
#include <string.h>

/*
 * Return 1 when [offset, offset + filesz) lies entirely inside an image of
 * `len` bytes.  Zero-length ranges are accepted at offset == len, but an
 * offset past the end is never accepted.
 */
static int image_range_ok(uint32_t offset, uint32_t filesz, size_t len)
{
    if ((size_t)offset > len) {
        return 0;
    }
    return (size_t)filesz <= len - (size_t)offset;
}

/*
 * Return 1 when [vaddr, vaddr + size) lies entirely inside a memory region of
 * `memsz` bytes.
 */
static int memory_range_ok(uint32_t vaddr, uint32_t size, size_t memsz)
{
    if ((size_t)vaddr > memsz) {
        return 0;
    }
    return (size_t)size <= memsz - (size_t)vaddr;
}

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const unsigned char *img = (const unsigned char *)image;
    bl_header hdr;
    bl_segment segs[BL_MAX_SEGMENTS];
    size_t table_size;
    uint32_t i;
    uint32_t j;

    if (img == NULL || mem == NULL || entry == NULL) {
        return -BL_EINVAL;
    }

    if (len < sizeof(hdr)) {
        return -BL_EFAULT;
    }

    memcpy(&hdr, img, sizeof(hdr));

    if (hdr.magic != BL_MAGIC) {
        return -BL_EINVAL;
    }
    if (hdr.nseg < 1u || hdr.nseg > (uint32_t)BL_MAX_SEGMENTS) {
        return -BL_EINVAL;
    }

    table_size = (size_t)hdr.nseg * sizeof(bl_segment);
    if (table_size > len - sizeof(hdr)) {
        return -BL_EFAULT;
    }

    memcpy(segs, img + sizeof(hdr), table_size);

    /*
     * Validate every descriptor before touching destination memory, so a
     * failing load leaves `mem` unchanged.
     */
    for (i = 0; i < hdr.nseg; ++i) {
        if (segs[i].filesz > segs[i].memsz) {
            return -BL_EINVAL;
        }
        if (!image_range_ok(segs[i].offset, segs[i].filesz, len)) {
            return -BL_EFAULT;
        }
        if (!memory_range_ok(segs[i].vaddr, segs[i].memsz, memsz)) {
            return -BL_EFAULT;
        }
    }

    /* Reject pairs of non-empty segments whose memory ranges intersect. */
    for (i = 0; i < hdr.nseg; ++i) {
        uint64_t start = (uint64_t)segs[i].vaddr;
        uint64_t end = start + (uint64_t)segs[i].memsz;

        for (j = i + 1; j < hdr.nseg; ++j) {
            uint64_t other_start = (uint64_t)segs[j].vaddr;
            uint64_t other_end = other_start + (uint64_t)segs[j].memsz;

            if (start < end && other_start < other_end &&
                start < other_end && other_start < end) {
                return -BL_EOVERLAP;
            }
        }
    }

    /* The entry point must fall inside some loaded segment. */
    {
        int entry_found = 0;

        for (i = 0; i < hdr.nseg; ++i) {
            uint64_t start = (uint64_t)segs[i].vaddr;
            uint64_t end = start + (uint64_t)segs[i].memsz;

            if ((uint64_t)hdr.entry >= start &&
                (uint64_t)hdr.entry < end) {
                entry_found = 1;
                break;
            }
        }
        if (!entry_found) {
            return -BL_EBADENTRY;
        }
    }

    for (i = 0; i < hdr.nseg; ++i) {
        unsigned char *dst = mem + segs[i].vaddr;

        if (segs[i].filesz != 0) {
            memmove(dst, img + segs[i].offset, (size_t)segs[i].filesz);
        }
        if (segs[i].memsz > segs[i].filesz) {
            memset(dst + segs[i].filesz, 0,
                   (size_t)(segs[i].memsz - segs[i].filesz));
        }
    }

    *entry = hdr.entry;
    return 0;
}
