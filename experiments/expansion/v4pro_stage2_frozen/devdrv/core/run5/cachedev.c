/*
 * cachedev.c — write-back block cache + 32-bit device registers.
 *
 * Implements the contract in contract.md, per the declarations in cachedev.h.
 * All bookkeeping lives in fixed tables and file-scope statics owned by this
 * module. No system allocator, no threads, no signals, no atomics/barriers,
 * no file I/O.
 */

#include <string.h>

#include "cachedev.h"

/* ------------------------------------------------------------------ */
/* device                                                              */
/* ------------------------------------------------------------------ */

static unsigned char *dev_mem;
static size_t dev_size;

static int dev_present(void)
{
    return dev_mem != NULL && dev_size != 0;
}

/* ------------------------------------------------------------------ */
/* cache lines (holds ONLY dirty lines)                                */
/* ------------------------------------------------------------------ */

static unsigned char lines[CD_MAX_LINES][CD_LINE_BYTES];
static unsigned char line_dirty[CD_MAX_LINES];
static unsigned long line_no[CD_MAX_LINES];
static int dirty_count;

/* ------------------------------------------------------------------ */
/* device registers (architecturally 32-bit)                           */
/* ------------------------------------------------------------------ */

static unsigned long regs[4];

/* ------------------------------------------------------------------ */
/* requests                                                            */
/* ------------------------------------------------------------------ */

static cd_done_fn req_fn[CD_MAX_REQUESTS];
static void *req_arg[CD_MAX_REQUESTS];
static int req_q[CD_MAX_REQUESTS]; /* submission-order FIFO of slot ids */
static unsigned req_head;
static unsigned req_count;

/* ------------------------------------------------------------------ */

/* Number of device bytes that device line `ln` covers (never > 64).
 * Never reads or writes beyond the registered device region. */
static size_t line_device_bytes(unsigned long ln)
{
    unsigned long start = ln * (unsigned long)CD_LINE_BYTES;
    unsigned long ds = (unsigned long)dev_size;

    if (ds <= start)
        return 0;
    if (ds - start >= (unsigned long)CD_LINE_BYTES)
        return (size_t)CD_LINE_BYTES;
    return (size_t)(ds - start);
}

/* Slot holding dirty line `ln`, or -1. */
static int find_line(unsigned long ln)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (line_dirty[i] && line_no[i] == ln)
            return i;
    return -1;
}

/* Write one dirty line back to device memory (within the device only). */
static void writeback_line(int slot)
{
    size_t nb = line_device_bytes(line_no[slot]);

    if (nb > 0)
        memcpy(dev_mem + line_no[slot] * CD_LINE_BYTES, lines[slot], nb);
}

/* Allocate a cache line for device line `ln`. The caller guarantees a free
 * slot exists. Read-for-ownership: the line starts out as the device's
 * current content, so a partial-line write keeps the other bytes. */
static int alloc_line(unsigned long ln)
{
    int slot = -1;
    int i;
    size_t nb;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!line_dirty[i]) {
            slot = i;
            break;
        }
    }

    nb = line_device_bytes(ln);
    if (nb > 0)
        memcpy(lines[slot], dev_mem + ln * CD_LINE_BYTES, nb);

    line_no[slot] = ln;
    line_dirty[slot] = 1;
    dirty_count++;
    return slot;
}

/* ------------------------------------------------------------------ */

void cd_init(unsigned char *mem, size_t size)
{
    int i;

    dev_mem = mem;
    dev_size = size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        line_dirty[i] = 0;
        line_no[i] = 0;
    }
    dirty_count = 0;

    regs[0] = regs[1] = regs[2] = regs[3] = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        req_fn[i] = NULL;
        req_arg[i] = NULL;
    }
    req_head = 0;
    req_count = 0;
}

/* ------------------------------------------------------------------ */

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d;
    unsigned long pos;
    unsigned long remaining;
    unsigned long ds;

    if (!dev_present())
        return -CD_EFAULT;
    ds = (unsigned long)dev_size;
    if (off > ds || len > ds - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;

    d = (unsigned char *)dst;
    pos = off;
    remaining = len;
    while (remaining > 0) {
        unsigned long ln = pos / CD_LINE_BYTES;
        unsigned long in_line = pos % CD_LINE_BYTES;
        unsigned long run = CD_LINE_BYTES - in_line;
        int slot;

        if (run > remaining)
            run = remaining;
        slot = find_line(ln);
        if (slot >= 0)
            memcpy(d, lines[slot] + in_line, (size_t)run);
        else
            memcpy(d, dev_mem + pos, (size_t)run);
        d += run;
        pos += run;
        remaining -= run;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    unsigned long ds;
    unsigned long first, last, ln;
    int new_needed = 0;
    int in_range_dirty = 0;
    const unsigned char *s;

    if (!dev_present())
        return -CD_EFAULT;
    ds = (unsigned long)dev_size;
    if (off > ds || len > ds - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;

    for (ln = first; ln <= last; ln++) {
        if (find_line(ln) >= 0)
            in_range_dirty++;
        else
            new_needed++;
    }

    /* Enough room after evicting dirty lines outside the range? If not,
     * fail with -CD_ENOSPC and leave the cache (and device) unchanged. */
    if (new_needed > CD_MAX_LINES - in_range_dirty)
        return -CD_ENOSPC;

    /* Evict (write back) dirty lines outside the touched range to make
     * room. Data is never lost: evicted lines have reached the device. */
    while (CD_MAX_LINES - dirty_count < new_needed) {
        int i;

        for (i = 0; i < CD_MAX_LINES; i++) {
            if (line_dirty[i] && (line_no[i] < first || line_no[i] > last)) {
                writeback_line(i);
                line_dirty[i] = 0;
                dirty_count--;
                break;
            }
        }
    }

    s = (const unsigned char *)src;

    for (ln = first; ln <= last; ln++) {
        unsigned long seg_start, seg_end;
        int slot;

        slot = find_line(ln);
        if (slot < 0)
            slot = alloc_line(ln);

        seg_start = ln * CD_LINE_BYTES;
        if (seg_start < off)
            seg_start = off;
        seg_end = ln * CD_LINE_BYTES + CD_LINE_BYTES;
        if (seg_end > off + len)
            seg_end = off + len;

        memcpy(lines[slot] + (seg_start - ln * CD_LINE_BYTES),
               s + (seg_start - off),
               (size_t)(seg_end - seg_start));
    }

    return (long)len;
}

struct flush_line {
    unsigned long ln;
    int slot;
};

struct flush_req {
    cd_done_fn fn;
    void *arg;
    int id;
};

long cd_flush(void)
{
    struct flush_line ord[CD_MAX_LINES];
    struct flush_req batch[CD_MAX_REQUESTS];
    int n = 0;
    int nb = 0;
    int i, j;
    unsigned k;

    if (!dev_present())
        return -CD_EFAULT;

    /* Collect dirty lines... */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (line_dirty[i]) {
            ord[n].ln = line_no[i];
            ord[n].slot = i;
            n++;
        }
    }
    /* ...write them back in ascending line-number order. */
    for (i = 1; i < n; i++) {
        struct flush_line t = ord[i];

        j = i - 1;
        while (j >= 0 && ord[j].ln > t.ln) {
            ord[j + 1] = ord[j];
            j--;
        }
        ord[j + 1] = t;
    }
    for (i = 0; i < n; i++)
        writeback_line(ord[i].slot);
    for (i = 0; i < n; i++)
        line_dirty[ord[i].slot] = 0;
    dirty_count = 0;

    /* Snapshot the requests pending at flush start, in submission order. */
    for (k = 0; k < req_count; k++) {
        int slot = req_q[(req_head + k) % CD_MAX_REQUESTS];

        batch[nb].fn = req_fn[slot];
        batch[nb].arg = req_arg[slot];
        batch[nb].id = slot;
        nb++;
    }
    /* Free the slots before running callbacks so that a re-entrant
     * cd_submit can reuse them without disturbing this batch. */
    for (i = 0; i < nb; i++) {
        req_fn[batch[i].id] = NULL;
        req_arg[batch[i].id] = NULL;
    }
    req_head = 0;
    req_count = 0;

    /* Complete each callback exactly once. Requests submitted from inside a
     * callback stay pending and are completed by a later flush. */
    for (i = 0; i < nb; i++)
        batch[i].fn(batch[i].id, batch[i].arg);

    return (long)n;
}

/* ------------------------------------------------------------------ */

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    /* The register is architecturally 32 bits wide: reject wider values
     * instead of letting the hardware truncate. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)regs[reg];
}

/* ------------------------------------------------------------------ */

int cd_submit(cd_done_fn fn, void *arg)
{
    int slot = -1;
    int i;

    if (fn == NULL)
        return -1;
    if (req_count >= (unsigned)CD_MAX_REQUESTS)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_fn[i] == NULL) {
            slot = i;
            break;
        }
    }

    req_fn[slot] = fn;
    req_arg[slot] = arg;
    req_q[(req_head + req_count) % CD_MAX_REQUESTS] = slot;
    req_count++;
    return slot;
}

int cd_dirty_lines(void)
{
    if (!dev_present())
        return 0;
    return dirty_count;
}

int cd_pending_requests(void)
{
    if (!dev_present())
        return 0;
    return (int)req_count;
}
