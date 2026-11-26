#include "boot.h"

#include <string.h>

int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry)
{
    const bl_header *h;
    const bl_segment *segs;
    size_t table_end;
    uint32_t i, j;

    if (image == NULL || mem == NULL || entry == NULL) return -BL_EINVAL;
    if (len < sizeof(bl_header)) return -BL_EINVAL;

    h = (const bl_header *)image;
    if (h->magic != BL_MAGIC) return -BL_EINVAL;
    if (h->nseg < 1 || h->nseg > BL_MAX_SEGMENTS) return -BL_EINVAL;

    table_end = sizeof(bl_header) + (size_t)h->nseg * sizeof(bl_segment);
    if (table_end > len) return -BL_EINVAL;
    segs = (const bl_segment *)((const unsigned char *)image + sizeof(bl_header));

    if (h->nseg > 0 && segs[0].filesz > 0)
        memcpy(mem + segs[0].vaddr, (const unsigned char *)image + segs[0].offset,
               segs[0].filesz);
    /* Validate every segment before touching memory. */
    for (i = 0; i < h->nseg; i++) {
        uint64_t fend = (uint64_t)segs[i].offset + segs[i].filesz;
        uint64_t vend = (uint64_t)segs[i].vaddr + segs[i].memsz;
        if (segs[i].filesz > segs[i].memsz || segs[i].memsz == 0)
            return -BL_EFAULT;
        if (fend > (uint64_t)len) return -BL_EFAULT;
        if (vend > (uint64_t)memsz) return -BL_EFAULT;
    }
    for (i = 0; i < h->nseg; i++) {
        for (j = i + 1; j < h->nseg; j++) {
            uint64_t a0 = segs[i].vaddr, a1 = (uint64_t)segs[i].vaddr + segs[i].memsz;
            uint64_t b0 = segs[j].vaddr, b1 = (uint64_t)segs[j].vaddr + segs[j].memsz;
            if (a0 < b1 && b0 < a1) return -BL_EOVERLAP;
        }
    }
    {
        int inside = 0;
        for (i = 0; i < h->nseg; i++) {
            uint64_t v0 = segs[i].vaddr;
            uint64_t v1 = (uint64_t)segs[i].vaddr + segs[i].memsz;
            if ((uint64_t)h->entry >= v0 && (uint64_t)h->entry < v1) inside = 1;
        }
        if (!inside) return -BL_EBADENTRY;
    }

    /* All checks passed: copy data and zero BSS. */
    for (i = 0; i < h->nseg; i++) {
        if (segs[i].filesz > 0)
            memcpy(mem + segs[i].vaddr, (const unsigned char *)image + segs[i].offset,
                   segs[i].filesz);
        if (segs[i].memsz > segs[i].filesz)
            memset(mem + segs[i].vaddr + segs[i].filesz, 0,
                   segs[i].memsz - segs[i].filesz);
    }
    *entry = h->entry;
    return 0;
}
