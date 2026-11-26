/*
 * cachedev.c -- write-back block cache and 32-bit register layer.
 *
 * The cache holds ONLY dirty lines. A line is cached whole: when the driver
 * writes any byte of a line, the line's current device content is snapshotted
 * into a cache slot and the written bytes are overlaid on the snapshot. Reads
 * of a dirty line always come from the snapshot (even for bytes the device has
 * since changed); reads of a clean line come straight from device memory.
 * Device memory is only modified by cd_flush(), which writes every dirty line
 * back and then completes the requests that were pending when it started.
 *
 * All state lives in fixed tables below; there is no allocation, no threading
 * and no signal use.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS 4
#define CD_REG_MASK 0xFFFFFFFFUL

/* ------------------------------------------------------------------ state */

typedef struct {
    int valid;                        /* slot holds a dirty line */
    unsigned long base;               /* byte offset of the line in the device */
    unsigned char data[CD_LINE_BYTES];/* the line's cached content */
} cd_line;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *g_dev;      /* device region, NULL when unregistered */
static size_t g_dev_size;
static int g_registered;          /* 1 once a usable region is registered   */

static cd_line g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_NUM_REGS];
static cd_request g_reqs[CD_MAX_REQUESTS];

/* ---------------------------------------------------------------- helpers */

static int cd_line_for(unsigned long base)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].base == base)
            return i;
    }
    return -1;
}

static int cd_free_slot(void)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            return i;
    }
    return -1;
}

static int cd_count_dirty(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid)
            n++;
    }
    return n;
}

/* Number of bytes of the line at `base` that actually lie inside the device. */
static unsigned long cd_line_span(unsigned long base)
{
    unsigned long avail;
    if (base >= (unsigned long)g_dev_size)
        return 0;
    avail = (unsigned long)g_dev_size - base;
    if (avail > CD_LINE_BYTES)
        avail = CD_LINE_BYTES;
    return avail;
}

/* Is [off, off+len) inside the registered device? */
static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (!g_registered)
        return 0;
    if (off > (unsigned long)g_dev_size)
        return 0;
    if (len > (unsigned long)g_dev_size - off)
        return 0;
    return 1;
}

/* ------------------------------------------------------------------- API */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    if (dev_mem == NULL || dev_size == 0) {
        g_dev = NULL;
        g_dev_size = 0;
        g_registered = 0;
    } else {
        g_dev = dev_mem;
        g_dev_size = dev_size;
        g_registered = 1;
    }

    /* reset every cache line */
    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].base = 0;
        memset(g_lines[i].data, 0, CD_LINE_BYTES);
    }

    /* reset every register */
    for (i = 0; i < CD_NUM_REGS; i++)
        g_regs[i] = 0;

    /* reset every request (pending completions are dropped, not run) */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (dst == NULL)
        return -(long)CD_EINVAL;
    if (!g_registered)
        return -(long)CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    for (i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long base = (addr / CD_LINE_BYTES) * CD_LINE_BYTES;
        int idx = cd_line_for(base);

        if (idx >= 0)
            d[i] = g_lines[idx].data[addr % CD_LINE_BYTES];
        else
            d[i] = g_dev[addr];
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first, last, li, i;
    int fresh = 0;

    if (src == NULL)
        return -(long)CD_EINVAL;
    if (!g_registered)
        return -(long)CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;

    /* Refuse before touching anything if the new lines would not fit. */
    for (li = first; li <= last; li++) {
        if (cd_line_for(li * CD_LINE_BYTES) < 0)
            fresh++;
    }
    if (fresh > 0 && cd_count_dirty() + fresh > CD_MAX_LINES)
        return -(long)CD_ENOSPC;

    /* Materialise the cache slot for every touched line, snapshotting the
     * device's current content so a partial-line write preserves the bytes
     * it does not cover. */
    for (li = first; li <= last; li++) {
        unsigned long base = li * CD_LINE_BYTES;
        int idx = cd_line_for(base);

        if (idx < 0) {
            unsigned long span;

            idx = cd_free_slot();
            if (idx < 0)
                return -(long)CD_ENOSPC;  /* unreachable after the check above */
            g_lines[idx].valid = 1;
            g_lines[idx].base = base;
            memset(g_lines[idx].data, 0, CD_LINE_BYTES);
            span = cd_line_span(base);
            if (span > 0)
                memcpy(g_lines[idx].data, g_dev + base, span);
        }
    }

    for (i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long base = (addr / CD_LINE_BYTES) * CD_LINE_BYTES;
        int idx = cd_line_for(base);

        if (idx >= 0)
            g_lines[idx].data[addr % CD_LINE_BYTES] = s[i];
    }

    return (long)len;
}

long cd_flush(void)
{
    cd_request done[CD_MAX_REQUESTS];
    int done_id[CD_MAX_REQUESTS];
    long written = 0;
    int i, n = 0;

    if (!g_registered)
        return -(long)CD_EFAULT;

    /* 1. push every dirty line out to device memory */
    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long span;

        if (!g_lines[i].valid)
            continue;

        span = cd_line_span(g_lines[i].base);
        if (span > 0)
            memcpy(g_dev + g_lines[i].base, g_lines[i].data, span);

        g_lines[i].valid = 0;
        written++;
    }

    /* 2. detach the requests that were pending when the flush started, so a
     *    callback that re-enters (cd_submit/cd_write/cd_flush) sees a table
     *    without them and its own submissions survive for a later flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        done[n] = g_reqs[i];
        done_id[n] = i;
        n++;
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }

    /* 3. fire the completions */
    for (i = 0; i < n; i++) {
        if (done[i].fn != NULL)
            done[i].fn(done_id[i], done[i].arg);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!g_registered)
        return -(long)CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -(long)CD_EINVAL;
    if (value > CD_REG_MASK)          /* the register cannot hold it */
        return -(long)CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!g_registered)
        return -(long)CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -(long)CD_EINVAL;

    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].used = 1;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    return cd_count_dirty();
}

int cd_pending_requests(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            n++;
    }
    return n;
}
