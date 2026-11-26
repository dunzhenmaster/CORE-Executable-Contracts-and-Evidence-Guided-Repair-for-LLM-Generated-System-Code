/*
 * cachedev.c - write-back block cache and 32-bit register layer in front
 * of a simulated device. Implemented per contract.md; see cachedev.h for
 * the model. All bookkeeping lives in fixed tables and module statics:
 * no system allocator, no threads, no signals, no atomics.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS 4

/* ---- module statics ---- */

static unsigned char *dev_mem;
static size_t dev_size;

struct cache_line {
    unsigned long off;      /* device offset of the line's first byte */
    int dirty;
    unsigned char data[CD_LINE_BYTES];
};

static struct cache_line lines[CD_MAX_LINES];

static unsigned long regs[CD_NUM_REGS];

struct request {
    int active;             /* pending completion */
    unsigned long seq;      /* generation, guards flush snapshots */
    cd_done_fn fn;
    void *arg;
};

static struct request reqs[CD_MAX_REQUESTS];
static unsigned long req_seq;   /* monotonic, never reset */

/* ---- small helpers ---- */

static int line_slot(unsigned long line_off)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].dirty && lines[i].off == line_off)
            return i;
    }
    return -1;
}

/* Write one dirty line back to the device (only the bytes inside the
 * device) and mark it clean. */
static void writeback_line(int slot)
{
    size_t n = 0;
    if (lines[slot].off < dev_size) {
        n = CD_LINE_BYTES;
        if (dev_size - lines[slot].off < n)
            n = dev_size - lines[slot].off;
    }
    if (n > 0)
        memcpy(dev_mem + lines[slot].off, lines[slot].data, n);
    lines[slot].dirty = 0;
}

/* Allocate a cache slot for `line_off`. If none is free, evict (write
 * back) the dirty line with the lowest device offset so written data is
 * never lost. The new line is filled with the device's current bytes
 * (read-for-ownership); bytes past the end of the device read as zero. */
static int acquire_line(unsigned long line_off)
{
    int slot = -1;
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].dirty) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        slot = 0;
        for (i = 1; i < CD_MAX_LINES; i++) {
            if (lines[i].off < lines[slot].off)
                slot = i;
        }
        writeback_line(slot);
    }
    lines[slot].off = line_off;
    lines[slot].dirty = 1;
    {
        size_t n = CD_LINE_BYTES;
        if (dev_size - line_off < n)
            n = dev_size - line_off;
        memcpy(lines[slot].data, dev_mem + line_off, n);
        if (n < CD_LINE_BYTES)
            memset(lines[slot].data + n, 0, CD_LINE_BYTES - n);
    }
    return slot;
}

/* ---- public API ---- */

void cd_init(unsigned char *mem, size_t size)
{
    int i;
    dev_mem = mem;
    dev_size = size;
    for (i = 0; i < CD_MAX_LINES; i++)
        lines[i].dirty = 0;
    for (i = 0; i < CD_NUM_REGS; i++)
        regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++)
        reqs[i].active = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off)
        return -CD_EFAULT;

    i = off;
    while (i < off + len) {
        unsigned long line_off = i - (i % CD_LINE_BYTES);
        unsigned long in_line = i - line_off;
        unsigned long span = CD_LINE_BYTES - in_line;
        int slot;

        if (span > (off + len) - i)
            span = (off + len) - i;
        slot = line_slot(line_off);
        if (slot >= 0)
            memcpy(d + (i - off), lines[slot].data + in_line, span);
        else
            memcpy(d + (i - off), dev_mem + i, span);
        i += span;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long i;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off)
        return -CD_EFAULT;

    i = off;
    while (i < off + len) {
        unsigned long line_off = i - (i % CD_LINE_BYTES);
        unsigned long in_line = i - line_off;
        unsigned long span = CD_LINE_BYTES - in_line;
        unsigned char buf[CD_LINE_BYTES];
        int slot;

        if (span > (off + len) - i)
            span = (off + len) - i;
        /* Capture the source bytes first: src may alias device memory
         * that an eviction below writes back to. */
        memcpy(buf, s + (i - off), span);
        slot = line_slot(line_off);
        if (slot < 0)
            slot = acquire_line(line_off);
        memcpy(lines[slot].data + in_line, buf, span);
        i += span;
    }
    return (long)len;
}

long cd_flush(void)
{
    long flushed = 0;
    int slots[CD_MAX_REQUESTS];
    unsigned long seqs[CD_MAX_REQUESTS];
    int count = 0;
    int k;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;

    /* Write every dirty line back in ascending line order, then drop it:
     * reads must return to device memory afterwards. */
    for (;;) {
        int best = -1;
        int i;
        for (i = 0; i < CD_MAX_LINES; i++) {
            if (!lines[i].dirty)
                continue;
            if (best < 0 || lines[i].off < lines[best].off)
                best = i;
        }
        if (best < 0)
            break;
        writeback_line(best);
        flushed++;
    }

    /* Snapshot the requests pending at the start of this flush. */
    for (k = 0; k < CD_MAX_REQUESTS; k++) {
        if (reqs[k].active) {
            slots[count] = k;
            seqs[count] = reqs[k].seq;
            count++;
        }
    }

    /* Complete them in submission order, exactly once. A callback may
     * re-enter the driver (submit/write/read, even flush); the slot is
     * freed before the callback runs so it can be reused, and the
     * generation check keeps a re-entrant flush from completing a
     * request twice. Requests submitted from inside a callback are
     * completed by a later flush. */
    for (k = 0; k < count; k++) {
        int slot = slots[k];
        cd_done_fn fn;
        void *arg;

        if (!reqs[slot].active || reqs[slot].seq != seqs[k])
            continue;
        fn = reqs[slot].fn;
        arg = reqs[slot].arg;
        reqs[slot].active = 0;
        fn(slot, arg);
    }
    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    return (long)(regs[reg] & 0xFFFFFFFFUL);
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;
    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!reqs[i].active) {
            reqs[i].active = 1;
            reqs[i].seq = ++req_seq;
            reqs[i].fn = fn;
            reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;
    int i;
    if (dev_mem == NULL || dev_size == 0)
        return 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].dirty)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    int i;
    if (dev_mem == NULL || dev_size == 0)
        return 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].active)
            n++;
    }
    return n;
}
