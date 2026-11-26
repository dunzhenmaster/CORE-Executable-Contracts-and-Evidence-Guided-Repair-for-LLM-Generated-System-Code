#ifndef BOOT_H
#define BOOT_H

#include <stddef.h>
#include <stdint.h>

/*
 * Minimal image loader (bootloader-style, no I/O).
 *
 * Model
 * -----
 * An image is a header followed by a segment table followed by segment data.
 * The caller provides the image bytes and a destination memory region; the
 * loader validates the image, copies every segment's file bytes, zeroes each
 * segment's BSS tail, and reports the entry address.
 *
 * Image layout (little-endian):
 *
 *   struct bl_header   { magic, entry, nseg }        12 bytes at offset 0
 *   struct bl_segment  { offset, vaddr, filesz, memsz } 16 bytes each
 *   data ...
 *
 * All values are unsigned 32-bit. Addresses refer to the destination memory
 * region, whose size is `memsz` bytes. The loader does not execute anything and
 * does not touch memory outside the destination region.
 *
 * Return value: 0 on success, or the negated error code below.
 */

#define BL_MAGIC 0x424C4F41u   /* "BLOA" */

#define BL_MAX_SEGMENTS 8

#define BL_EINVAL    1   /* malformed header, table or argument */
#define BL_EFAULT    2   /* a byte range is outside the image or memory */
#define BL_EOVERLAP  3   /* two segments occupy overlapping memory */
#define BL_EBADENTRY 4   /* the entry address is not inside a loaded segment */

typedef struct {
    uint32_t magic;    /* BL_MAGIC */
    uint32_t entry;    /* entry virtual address */
    uint32_t nseg;     /* number of segments, 1 .. BL_MAX_SEGMENTS */
} bl_header;

typedef struct {
    uint32_t offset;   /* byte offset of this segment's data in the image */
    uint32_t vaddr;    /* destination address in the memory region */
    uint32_t filesz;   /* bytes copied from the image */
    uint32_t memsz;    /* bytes occupied in memory (at least filesz) */
} bl_segment;

/*
 * Load `image` (len bytes) into `mem` (memsz bytes).
 * On success returns 0 and stores the entry address in *entry.
 * On failure returns a negated BL_* code; the destination memory must not have
 * been modified.
 */
int bl_load(const void *image, size_t len, unsigned char *mem, size_t memsz,
            uint32_t *entry);

#endif /* BOOT_H */
