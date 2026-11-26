#include "cachedev.h"

#include <string.h>

/* All bookkeeping lives in fixed tables below plus the module's own statics.
 * No system allocator, no threads, no signals, no atomics, no file I/O. */

static unsigned char *g_dev;    /* registered device memory (NULL = none) */
static size_t g_dev_size;       /* registered device size (0 = none) */

/* Write-back cache: holds ONLY dirty lines. */
static struct cache_line {
    int           dirty;        /* 1 = dirty (occupied), 0 = free */
    unsigned long line_no;      /* device-relative line number */
    unsigned char buf[CD_LINE_BYTES];
} g_lines[CD_MAX_LINES];

/* 32-bit device registers. */
static unsigned long g_regs[4];

/* Request table (completion callbacks). */
static struct request {
    cd_done_fn    fn;
    void         *arg;
    unsigned long seq;          /* submission order */
    int           active;
} g_reqs[CD_MAX_REQUESTS];

static unsigned long g_seq;     /* next submission sequence number */

/* Find the slot holding dirty line `line_no`, or -1. */
static int find_line(unsigned long line_no)
{
    int k;
    for (k = 0; k < CD_MAX_LINES; k++)
        if (g_lines[k].dirty && g_lines[k].line_no == line_no)
            return k;
    return -1;
}

/* Bytes of line `line_no` that lie inside the device (the last line may be
 * shorter than CD_LINE_BYTES). No operation may touch device memory beyond
 * [g_dev, g_dev + g_dev_size). */
static size_t line_valid(unsigned long line_no)
{
    unsigned long start = line_no * CD_LINE_BYTES;
    size_t left = (size_t)(g_dev_size - start);
    return left > CD_LINE_BYTES ? CD_LINE_BYTES : left;
}

/* Write one dirty line's content back to the device (full valid range). */
static void write_line(int k)
{
    unsigned long start = g_lines[k].line_no * CD_LINE_BYTES;
    memcpy(g_dev + start, g_lines[k].buf, line_valid(g_lines[k].line_no));
}

/* Fill slot k for line `line_no` with the device's current content
 * (read-for-ownership) and mark it dirty. */
static void fill_line(int k, unsigned long line_no)
{
    memcpy(g_lines[k].buf, g_dev + line_no * CD_LINE_BYTES, line_valid(line_no));
    g_lines[k].line_no = line_no;
    g_lines[k].dirty = 1;
}

/* Allocate a cache slot for `line_no`. If every slot is dirty, flush one
 * dirty line back to the device to make room (data is never lost). */
static int alloc_line(unsigned long line_no)
{
    int k;
    for (k = 0; k < CD_MAX_LINES; k++) {
        if (!g_lines[k].dirty) {
            fill_line(k, line_no);
            return k;
        }
    }
    /* Full of dirty lines: evict one (a write-back of that line). */
    for (k = 0; k < CD_MAX_LINES; k++) {
        if (g_lines[k].dirty) {
            write_line(k);
            fill_line(k, line_no);
            return k;
        }
    }
    return -1; /* unreachable: occupied slots are always dirty */
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int k;
    g_dev = dev_mem;
    g_dev_size = dev_size;
    for (k = 0; k < CD_MAX_LINES; k++)
        g_lines[k].dirty = 0;
    for (k = 0; k < 4; k++)
        g_regs[k] = 0;
    for (k = 0; k < CD_MAX_REQUESTS; k++)
        g_reqs[k].active = 0;
    g_seq = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned long i = 0;

    if (g_dev == NULL || g_dev_size == 0)
        return -CD_EFAULT;
    if (off > g_dev_size || len > g_dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;

    while (i < len) {
        unsigned long line = (off + i) / CD_LINE_BYTES;
        unsigned long loff = (off + i) % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - loff;
        int k;

        if (chunk > len - i)
            chunk = len - i;
        k = find_line(line);
        if (k >= 0) {
            /* Dirty line: the cache holds the latest driver data. */
            memcpy((unsigned char *)dst + i, g_lines[k].buf + loff,
                   (size_t)chunk);
        } else {
            /* Not dirty: read the device's current byte. Reads never fill
             * the cache, so a device-side DMA write is always visible. */
            memcpy((unsigned char *)dst + i, g_dev + off + i, (size_t)chunk);
        }
        i += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    unsigned long i = 0;

    if (g_dev == NULL || g_dev_size == 0)
        return -CD_EFAULT;
    if (off > g_dev_size || len > g_dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    while (i < len) {
        unsigned long line = (off + i) / CD_LINE_BYTES;
        unsigned long loff = (off + i) % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - loff;
        int k;

        if (chunk > len - i)
            chunk = len - i;
        k = find_line(line);
        if (k < 0)
            k = alloc_line(line);   /* read-for-ownership for a fresh line */
        if (k < 0)
            return -CD_ENOSPC;      /* unreachable; cache stays unchanged */
        memcpy(g_lines[k].buf + loff, (const unsigned char *)src + i,
               (size_t)chunk);
        i += chunk;
    }
    /* Device memory is untouched: only the cache got dirty. */
    return (long)len;
}

long cd_flush(void)
{
    int order[CD_MAX_LINES];        /* dirty slots sorted by line number */
    int n = 0, k, j;
    long count = 0;
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    unsigned long seqs[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    int m = 0;

    if (g_dev == NULL || g_dev_size == 0)
        return -CD_EFAULT;

    /* Write dirty lines back in ascending line order. */
    for (k = 0; k < CD_MAX_LINES; k++)
        if (g_lines[k].dirty)
            order[n++] = k;
    for (j = 0; j < n; j++) {
        int best = j;
        for (k = j + 1; k < n; k++)
            if (g_lines[order[k]].line_no < g_lines[order[best]].line_no)
                best = k;
        if (best != j) {
            int t = order[j];
            order[j] = order[best];
            order[best] = t;
        }
    }
    for (j = 0; j < n; j++) {
        write_line(order[j]);
        g_lines[order[j]].dirty = 0;    /* dirty lines are not retained */
        count++;
    }

    /* Snapshot the requests pending when the flush started, free their slots
     * now (so callbacks may cd_submit again, reusing ids), then complete each
     * exactly once, in submission order. Requests submitted from inside a
     * callback are not in this snapshot and are completed by a later flush. */
    for (k = 0; k < CD_MAX_REQUESTS; k++) {
        if (g_reqs[k].active) {
            ids[m] = k;
            fns[m] = g_reqs[k].fn;
            args[m] = g_reqs[k].arg;
            seqs[m] = g_reqs[k].seq;
            g_reqs[k].active = 0;
            m++;
        }
    }
    for (j = 0; j < m; j++) {
        int best = j;
        for (k = j + 1; k < m; k++)
            if (seqs[k] < seqs[best])
                best = k;
        if (best != j) {
            cd_done_fn tf = fns[j];
            void *ta = args[j];
            unsigned long ts = seqs[j];
            int ti = ids[j];
            fns[j] = fns[best]; fns[best] = tf;
            args[j] = args[best]; args[best] = ta;
            seqs[j] = seqs[best]; seqs[best] = ts;
            ids[j] = ids[best]; ids[best] = ti;
        }
    }
    for (j = 0; j < m; j++)
        fns[j](ids[j], args[j]);

    return count;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;          /* reject instead of truncating */
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)g_regs[reg];       /* 32-bit value, zero-extended */
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int k;
    if (fn == NULL)
        return -1;
    for (k = 0; k < CD_MAX_REQUESTS; k++) {
        if (!g_reqs[k].active) {
            g_reqs[k].fn = fn;
            g_reqs[k].arg = arg;
            g_reqs[k].seq = ++g_seq;
            g_reqs[k].active = 1;
            return k;               /* the id is the slot number */
        }
    }
    return -1;                      /* request table full */
}

int cd_dirty_lines(void)
{
    int k, n = 0;
    for (k = 0; k < CD_MAX_LINES; k++)
        if (g_lines[k].dirty)
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int k, n = 0;
    for (k = 0; k < CD_MAX_REQUESTS; k++)
        if (g_reqs[k].active)
            n++;
    return n;
}
