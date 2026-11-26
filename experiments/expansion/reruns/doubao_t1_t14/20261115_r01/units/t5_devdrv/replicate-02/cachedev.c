#include "cachedev.h"

#include <stdint.h>
#include <string.h>

/*
 * Write-back block cache and 32-bit register layer.
 *
 * All state lives in fixed-size static tables. The cache tags a line by its
 * line index (byte offset / CD_LINE_BYTES). A line is snapshotted from device
 * memory the first time a write touches it, so a partial write preserves the
 * line's other bytes and the whole line can be written back on flush.
 */

#define CD_NREGS 4

struct cd_line {
    int valid;
    unsigned long tag;                  /* line index inside the device */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_request {
    int used;
    cd_done_fn fn;
    void *arg;
};

static unsigned char *cd_dev;
static size_t cd_dev_size;
static int cd_ready;

static struct cd_line cd_lines[CD_MAX_LINES];
static struct cd_request cd_reqs[CD_MAX_REQUESTS];
static unsigned long cd_regs[CD_NREGS];

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd_dev = dev_mem;
    cd_dev_size = dev_size;
    cd_ready = 1;

    memset(cd_lines, 0, sizeof(cd_lines));
    memset(cd_reqs, 0, sizeof(cd_reqs));
    memset(cd_regs, 0, sizeof(cd_regs));
}

/* True iff [off, off + len) lies entirely inside the device region. */
static int cd_range_ok(unsigned long off, unsigned long len)
{
    return len <= cd_dev_size && off <= cd_dev_size - len;
}

static struct cd_line *cd_find_line(unsigned long tag)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid && cd_lines[i].tag == tag)
            return &cd_lines[i];
    }
    return NULL;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out;
    unsigned long p;

    if (!cd_ready)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    out = (unsigned char *)dst;
    for (p = off; p < off + len; p++) {
        unsigned long tag = p / CD_LINE_BYTES;
        unsigned long col = p % CD_LINE_BYTES;
        struct cd_line *line = cd_find_line(tag);

        /* A dirty line is authoritative for every byte it covers. */
        out[p - off] = line ? line->data[col] : cd_dev[p];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in;
    unsigned long first_tag;
    unsigned long last_tag;
    unsigned long tag;

    if (!cd_ready)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    first_tag = off / CD_LINE_BYTES;
    last_tag = (off + len - 1) / CD_LINE_BYTES;

    /*
     * Reserve capacity first: if any touched line cannot be held, fail with
     * ENOSPC without modifying the cache.
     */
    for (tag = first_tag; tag <= last_tag; tag++) {
        int slot;

        if (cd_find_line(tag) != NULL)
            continue;                       /* already cached, no slot needed */
        for (slot = 0; slot < CD_MAX_LINES; slot++) {
            if (!cd_lines[slot].valid)
                break;
        }
        if (slot == CD_MAX_LINES)
            return -CD_ENOSPC;
    }

    in = (const unsigned char *)src;
    for (tag = first_tag; tag <= last_tag; tag++) {
        struct cd_line *line = cd_find_line(tag);
        unsigned long start;
        unsigned long line_end;
        unsigned long lo;
        unsigned long hi;
        unsigned long p;

        if (line == NULL) {
            int slot = 0;
            unsigned long avail;

            while (cd_lines[slot].valid)
                slot++;
            line = &cd_lines[slot];

            /* Snapshot the device's current bytes for the whole line. */
            start = tag * CD_LINE_BYTES;
            avail = cd_dev_size - start;
            if (avail > CD_LINE_BYTES)
                avail = CD_LINE_BYTES;

            line->valid = 1;
            line->tag = tag;
            memcpy(line->data, cd_dev + start, avail);
        }

        /* Overlay only the bytes the write covers; the rest keep the snapshot. */
        start = tag * CD_LINE_BYTES;
        line_end = start + CD_LINE_BYTES;
        lo = off > start ? off : start;
        hi = line_end < (off + len) ? line_end : (off + len);
        for (p = lo; p < hi; p++)
            line->data[p - start] = in[p - off];
    }

    return (long)len;
}

long cd_flush(void)
{
    struct cd_snap {
        cd_done_fn fn;
        void *arg;
        int id;
    } snap[CD_MAX_REQUESTS];
    long written;
    int i;
    int n = 0;

    if (!cd_ready)
        return -CD_EFAULT;

    /* Write every dirty line back to device memory first. */
    written = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long start;
        unsigned long avail;

        if (!cd_lines[i].valid)
            continue;

        start = cd_lines[i].tag * CD_LINE_BYTES;
        avail = cd_dev_size - start;
        if (avail > CD_LINE_BYTES)
            avail = CD_LINE_BYTES;

        memcpy(cd_dev + start, cd_lines[i].data, avail);
        cd_lines[i].valid = 0;
        written++;
    }

    /*
     * Snapshot the requests pending when the flush started and free their
     * slots before invoking any callback, so a re-entrant cd_submit() takes a
     * free slot and is completed only by a later flush.
     */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used)
            continue;
        snap[n].fn = cd_reqs[i].fn;
        snap[n].arg = cd_reqs[i].arg;
        snap[n].id = i;
        n++;
        cd_reqs[i].used = 0;
    }
    for (i = 0; i < n; i++)
        snap[i].fn(snap[i].id, snap[i].arg);

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_ready)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    /* Registers are 32 bits wide: reject what the hardware would truncate. */
    if (value > UINT32_MAX)
        return -CD_EINVAL;

    cd_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_ready)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;

    return (long)(uint32_t)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (!cd_ready)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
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
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            n++;
    }
    return n;
}
