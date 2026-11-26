#include <stdint.h>

#include "cachedev.h"

/*
 * Block cache + 32-bit register layer in front of a caller-owned device
 * memory region. All state lives in fixed-size static tables; there is no
 * allocator use, no threading and no I/O.
 *
 * A cache line covers the 64-byte-aligned device block at tag * CD_LINE_BYTES.
 * Only bytes the driver has actually written are tracked (bit mask + local
 * copy): every other byte is read straight from device memory, so a DMA write
 * by the device stays visible until the driver overwrites that byte.
 */

struct cd_line {
    unsigned long tag;          /* device block index: byte offset / 64      */
    unsigned char data[CD_LINE_BYTES];
    uint64_t written;           /* bit i set: data[i] holds a driver write  */
    unsigned char valid;
    unsigned char dirty;
};

struct cd_request {
    cd_done_fn fn;
    void *arg;
    unsigned char used;
};

static unsigned char *cd_dev;
static size_t cd_dev_size;

static struct cd_line cd_lines[CD_MAX_LINES];
static uint32_t cd_regs[4];
static struct cd_request cd_reqs[CD_MAX_REQUESTS];

static struct cd_line *cd_find_line(unsigned long tag)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid && cd_lines[i].tag == tag)
            return &cd_lines[i];
    }
    return 0;
}

static struct cd_line *cd_alloc_line(unsigned long tag)
{
    struct cd_line *line = cd_find_line(tag);
    if (line)
        return line;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd_lines[i].valid) {
            line = &cd_lines[i];
            line->tag = tag;
            line->written = 0;
            line->dirty = 0;
            line->valid = 1;
            return line;
        }
    }
    return 0;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd_dev = dev_mem;
    cd_dev_size = dev_size;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        cd_lines[i].valid = 0;
        cd_lines[i].dirty = 0;
        cd_lines[i].tag = 0;
        cd_lines[i].written = 0;
    }
    for (int i = 0; i < 4; i++)
        cd_regs[i] = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        cd_reqs[i].used = 0;
        cd_reqs[i].fn = 0;
        cd_reqs[i].arg = 0;
    }
}

static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (!cd_dev)
        return 0;
    if (len > cd_dev_size)
        return 0;
    if (off > cd_dev_size - len)
        return 0;
    return 1;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (!dst)
        return -CD_EINVAL;
    if (len == 0)
        return 0;

    unsigned char *out = (unsigned char *)dst;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long tag = addr / CD_LINE_BYTES;
        unsigned int slot = (unsigned int)(addr % CD_LINE_BYTES);
        struct cd_line *line = cd_find_line(tag);

        if (line && (line->written & (uint64_t)1 << slot))
            out[i] = line->data[slot];       /* driver's unflushed write */
        else
            out[i] = cd_dev[addr];           /* current device memory (DMA) */
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (!src)
        return -CD_EINVAL;
    if (len == 0)
        return 0;

    /*
     * Capacity check first, touching no state: every distinct line the write
     * spans must already be cached or have a free slot. This makes an
     * ENOSPC failure leave the cache unchanged.
     */
    unsigned long first_tag = off / CD_LINE_BYTES;
    unsigned long last_tag = (off + len - 1) / CD_LINE_BYTES;
    for (unsigned long tag = first_tag; tag <= last_tag; tag++) {
        if (!cd_find_line(tag)) {
            int has_free = 0;
            for (int i = 0; i < CD_MAX_LINES; i++) {
                if (!cd_lines[i].valid) {
                    has_free = 1;
                    break;
                }
            }
            if (!has_free)
                return -CD_ENOSPC;
        }
    }

    for (unsigned long tag = first_tag; tag <= last_tag; tag++)
        cd_alloc_line(tag);

    const unsigned char *in = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long tag = addr / CD_LINE_BYTES;
        unsigned int slot = (unsigned int)(addr % CD_LINE_BYTES);
        struct cd_line *line = cd_find_line(tag);

        line->data[slot] = in[i];
        line->written |= (uint64_t)1 << slot;
        line->dirty = 1;
    }
    return (long)len;
}

long cd_flush(void)
{
    if (!cd_dev)
        return -CD_EFAULT;

    /*
     * Snapshot the requests pending at flush start. Slots are freed before any
     * callback runs, so a request submitted from inside a callback takes a
     * fresh slot and is completed by a later flush, never this one. Slot order
     * is submission order because every prior flush freed all slots.
     */
    struct cd_request snap[CD_MAX_REQUESTS];
    int snap_ids[CD_MAX_REQUESTS];
    int npending = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used) {
            snap[npending] = cd_reqs[i];
            snap_ids[npending] = i;
            npending++;
            cd_reqs[i].used = 0;
            cd_reqs[i].fn = 0;
            cd_reqs[i].arg = 0;
        }
    }

    /* Write back only the bytes the driver wrote: other bytes may hold fresh
     * DMA data that must not be clobbered. */
    long flushed = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *line = &cd_lines[i];
        if (!line->valid || !line->dirty)
            continue;

        unsigned long base = line->tag * CD_LINE_BYTES;
        for (int b = 0; b < CD_LINE_BYTES; b++) {
            if (line->written & ((uint64_t)1 << b))
                cd_dev[base + (unsigned long)b] = line->data[b];
        }
        flushed++;

        line->dirty = 0;
        line->written = 0;
        line->valid = 0;
        line->tag = 0;
    }

    for (int i = 0; i < npending; i++)
        snap[i].fn(snap_ids[i], snap[i].arg);

    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= 4)
        return -CD_EINVAL;
    cd_regs[reg] = (uint32_t)value;   /* hardware keeps the low 32 bits */
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= 4)
        return -CD_EINVAL;
    return (long)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (!fn)
        return -1;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used) {
            cd_reqs[i].used = 1;
            cd_reqs[i].fn = fn;
            cd_reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid && cd_lines[i].dirty)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            n++;
    }
    return n;
}
