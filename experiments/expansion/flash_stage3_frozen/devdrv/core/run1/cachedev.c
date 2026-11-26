/*
 * cachedev.c -- write-back block cache and 32-bit device registers in front of a
 * simulated device whose memory is owned by the caller.
 *
 * The cache holds ONLY dirty lines (lines the driver wrote and has not flushed).
 * Reads of a dirty line come from the cached copy; reads of any other line come
 * from the device memory as it stands right now (so device-side DMA writes are
 * visible immediately). All bookkeeping lives in fixed tables in this file.
 */

#include <string.h>

#include "cachedev.h"

#define CD_NREGS          4
#define CD_REG_VALUE_MAX  0xFFFFFFFFULL

typedef struct {
    int used;                          /* cache slot holds a dirty line          */
    unsigned long line;                /* line number inside the device           */
    unsigned char data[CD_LINE_BYTES]; /* full line image (valid bytes only)      */
} cd_line;

typedef struct {
    int used;
    unsigned long seq;                 /* submission order across slot reuse      */
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *g_dev_mem;
static size_t g_dev_size;

static cd_line g_lines[CD_MAX_LINES];
static cd_request g_reqs[CD_MAX_REQUESTS];
static unsigned int g_regs[CD_NREGS];
static unsigned long g_next_seq;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static int device_ok(void)
{
    return g_dev_mem != NULL && g_dev_size > 0;
}

/* Bytes of line `ln` that actually lie inside the device (the final line may
 * be shorter than CD_LINE_BYTES). Never returns 0 for a line that a validated
 * offset can address. */
static unsigned long line_bytes(unsigned long ln)
{
    size_t start = (size_t)(ln * CD_LINE_BYTES);
    size_t avail;

    if (start >= g_dev_size)
        return 0;
    avail = g_dev_size - start;
    return avail > (size_t)CD_LINE_BYTES ? (unsigned long)CD_LINE_BYTES
                                         : (unsigned long)avail;
}

static unsigned char *line_device_ptr(unsigned long ln)
{
    return g_dev_mem + (size_t)(ln * CD_LINE_BYTES);
}

static int line_find(unsigned long ln)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].line == ln)
            return i;
    }
    return -1;
}

/* Write one cached line back to the device, clamped to the device end. */
static void line_writeback(int slot)
{
    unsigned long n = line_bytes(g_lines[slot].line);

    if (n > 0)
        memcpy(line_device_ptr(g_lines[slot].line), g_lines[slot].data, n);
}

/* Make line `ln` resident and return its slot. If no slot is free, a dirty
 * line is flushed to the device to make room (no written data is lost), which
 * is safe because verifying the range and always having at least one dirty
 * line whenever the table is full guarantees progress. The new line is filled
 * with the device's current contents (read-for-ownership); the caller then
 * overwrites the written bytes. */
static int line_alloc(unsigned long ln)
{
    int slot = -1;
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        int victim = 0;

        for (i = 1; i < CD_MAX_LINES; i++) {
            if (g_lines[i].line < g_lines[victim].line)
                victim = i;
        }
        line_writeback(victim);
        slot = victim;
    }

    g_lines[slot].used = 1;
    g_lines[slot].line = ln;
    memset(g_lines[slot].data, 0, sizeof g_lines[slot].data);
    memcpy(g_lines[slot].data, line_device_ptr(ln), line_bytes(ln));
    return slot;
}

/* Range validation shared by cd_read() and cd_write(): [off, off+len) must lie
 * inside the device. Overflow safe. */
static int range_ok(unsigned long off, unsigned long len)
{
    unsigned long size = (unsigned long)g_dev_size;

    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* public interface                                                    */
/* ------------------------------------------------------------------ */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    g_dev_mem = dev_mem;
    g_dev_size = dev_size;

    memset(g_lines, 0, sizeof g_lines);
    memset(g_reqs, 0, sizeof g_reqs);
    memset(g_regs, 0, sizeof g_regs);
    g_next_seq = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long pos = 0;

    if (!device_ok())
        return -CD_EFAULT;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;                      /* no-op success, dst not inspected */
    if (dst == NULL)
        return -CD_EINVAL;

    while (pos < len) {
        unsigned long abs_off = off + pos;
        unsigned long ln = abs_off / CD_LINE_BYTES;
        unsigned long lo = abs_off % CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - lo;
        int idx;

        if (chunk > len - pos)
            chunk = len - pos;

        idx = line_find(ln);
        if (idx >= 0)
            memcpy(d + pos, g_lines[idx].data + lo, (size_t)chunk);
        else
            memcpy(d + pos, g_dev_mem + (size_t)abs_off, (size_t)chunk);
        pos += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long pos = 0;

    if (!device_ok())
        return -CD_EFAULT;
    if (!range_ok(off, len))
        return -CD_EFAULT;             /* rejected before any dirtying */
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    while (pos < len) {
        unsigned long abs_off = off + pos;
        unsigned long ln = abs_off / CD_LINE_BYTES;
        unsigned long lo = abs_off % CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - lo;
        int idx;

        if (chunk > len - pos)
            chunk = len - pos;

        idx = line_find(ln);
        if (idx < 0) {
            idx = line_alloc(ln);
            if (idx < 0)
                return -CD_ENOSPC;     /* unreachable: eviction always works */
        }
        memcpy(g_lines[idx].data + lo, s + pos, (size_t)chunk);
        pos += chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    long flushed = 0;
    int order[CD_MAX_REQUESTS];
    cd_request snap[CD_MAX_REQUESTS];
    int n = 0;
    int i;
    int j;

    if (!device_ok())
        return -CD_EFAULT;

    /* 1. Write every dirty line back in ascending line order, then drop it. */
    for (;;) {
        int idx = -1;

        for (i = 0; i < CD_MAX_LINES; i++) {
            if (g_lines[i].used &&
                (idx < 0 || g_lines[i].line < g_lines[idx].line))
                idx = i;
        }
        if (idx < 0)
            break;
        line_writeback(idx);
        g_lines[idx].used = 0;
        flushed++;
    }

    /* 2. Snapshot the requests pending right now, in submission order, and
     *    release all of their slots before any callback runs, so callbacks may
     *    re-enter cd_submit()/cd_write()/cd_read() and a re-entrant cd_flush()
     *    cannot complete these same requests twice. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            order[n++] = i;
    }
    for (i = 1; i < n; i++) {
        int key = order[i];

        j = i - 1;
        while (j >= 0 && g_reqs[order[j]].seq > g_reqs[key].seq) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
    for (i = 0; i < n; i++) {
        snap[i] = g_reqs[order[i]];
        g_reqs[order[i]].used = 0;
    }

    /* 3. Complete each pending request exactly once. Requests submitted from
     *    inside a callback are left pending for a later flush. */
    for (i = 0; i < n; i++) {
        cd_done_fn fn = snap[i].fn;
        void *arg = snap[i].arg;

        fn(order[i], arg);
    }

    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    if ((unsigned long long)value > CD_REG_VALUE_MAX)
        return -CD_EINVAL;             /* do not rely on hardware truncation */
    g_regs[reg] = (unsigned int)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)g_regs[reg];          /* 32-bit value, zero extended */
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int slot = -1;
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1;

    g_reqs[slot].used = 1;
    g_reqs[slot].seq = g_next_seq++;
    g_reqs[slot].fn = fn;
    g_reqs[slot].arg = arg;
    return slot;
}

int cd_dirty_lines(void)
{
    int count = 0;
    int i;

    if (!device_ok())
        return 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used)
            count++;
    }
    return count;
}

int cd_pending_requests(void)
{
    int count = 0;
    int i;

    if (!device_ok())
        return 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            count++;
    }
    return count;
}
