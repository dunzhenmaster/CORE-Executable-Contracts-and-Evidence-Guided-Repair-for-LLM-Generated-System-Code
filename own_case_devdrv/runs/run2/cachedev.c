/*
 * cachedev.c - block cache and register layer in front of a simulated device.
 *
 * Design
 * ------
 * The cache holds ONLY dirty lines. Each cache line is CD_LINE_BYTES bytes and
 * is tagged by its line index (byte offset / CD_LINE_BYTES). When a line is
 * first dirtied it is filled from device memory, so a partial-line write keeps
 * the device's bytes for the rest of the line; reads then return the cached
 * bytes for a dirty line and the device's current bytes otherwise. Dirty lines
 * reach device memory only in cd_flush(); flush never allocates (a full cache
 * with a line that is not already dirty makes cd_write fail with -CD_ENOSPC
 * and leaves the cache untouched).
 *
 * All bookkeeping lives in fixed static tables; no allocator, no threads, no
 * signals.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NREGS 4
#define CD_U32_MAX 0xFFFFFFFFUL

typedef struct {
    unsigned long tag;                 /* line index, = byte offset / CD_LINE_BYTES */
    int valid;                         /* 1 while the line holds dirtied data */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    cd_done_fn fn;
    void *arg;
    int used;
} cd_req_t;

static unsigned char *g_dev;           /* device region, NULL when unregistered */
static size_t g_size;                  /* size of the device region */
static int g_ready;                    /* 1 once a device region is registered */

static cd_line_t g_lines[CD_MAX_LINES];
static cd_req_t g_reqs[CD_MAX_REQUESTS];
static unsigned long g_regs[CD_NREGS];

/* ---- helpers ------------------------------------------------------------ */

static int line_find(unsigned long tag)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid && g_lines[i].tag == tag)
            return i;
    return -1;
}

static int line_free(void)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (!g_lines[i].valid)
            return i;
    return -1;
}

/* Number of bytes of the line with this tag that lie inside the device region.
 * The region need not be a multiple of CD_LINE_BYTES, so a trailing line can be
 * partial; bytes outside the region are never read from nor written to it. */
static size_t line_bytes(unsigned long tag)
{
    unsigned long start = tag * (unsigned long)CD_LINE_BYTES;
    size_t n;

    if (start >= (unsigned long)g_size)
        return 0;
    n = g_size - (size_t)start;
    return n > (size_t)CD_LINE_BYTES ? (size_t)CD_LINE_BYTES : n;
}

/* 1 when [off, off+len) lies inside the registered device region. */
static int in_range(unsigned long off, unsigned long len)
{
    if (off > (unsigned long)g_size)
        return 0;
    if (len > (unsigned long)g_size - off)
        return 0;
    return 1;
}

static int have_device(void)
{
    return g_ready && g_dev != NULL;
}

/* ---- init --------------------------------------------------------------- */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_dev = dev_mem;
    g_size = (dev_mem != NULL) ? dev_size : 0;
    g_ready = (dev_mem != NULL);

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].tag = 0;
        g_lines[i].valid = 0;
        memset(g_lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
        g_reqs[i].used = 0;
    }
    for (i = 0; i < CD_NREGS; i++)
        g_regs[i] = 0;
}

/* ---- cache path --------------------------------------------------------- */

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned long i;

    if (!have_device())
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!in_range(off, len))
        return -CD_EFAULT;

    for (i = 0; i < len; i++) {
        unsigned long pos = off + i;
        int idx = line_find(pos / (unsigned long)CD_LINE_BYTES);
        ((unsigned char *)dst)[i] = (idx >= 0)
            ? g_lines[idx].data[pos % (unsigned long)CD_LINE_BYTES]
            : g_dev[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    unsigned long first, last, tag, end;
    unsigned long nlines, needed;
    int free_slots, i;

    if (!have_device())
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (!in_range(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    end = off + len;                       /* exclusive, still inside device */
    first = off / (unsigned long)CD_LINE_BYTES;
    last = (end - 1) / (unsigned long)CD_LINE_BYTES;
    nlines = last - first + 1;

    /* Validate before touching anything: a write that cannot be cached must
     * leave the cache unchanged. */
    if (nlines > (unsigned long)CD_MAX_LINES)
        return -CD_ENOSPC;                 /* impossible: more lines than slots */

    free_slots = 0;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (!g_lines[i].valid)
            free_slots++;

    needed = 0;
    for (tag = first; tag <= last; tag++)
        if (line_find(tag) < 0)
            needed++;
    if (needed > (unsigned long)free_slots)
        return -CD_ENOSPC;

    /* Commit: every line is now either already dirty or has a free slot. */
    for (tag = first; tag <= last; tag++) {
        int idx = line_find(tag);
        unsigned long lstart = tag * (unsigned long)CD_LINE_BYTES;
        unsigned long wstart, wend;

        if (idx < 0) {
            size_t nb;
            idx = line_free();
            if (idx < 0)
                return -CD_ENOSPC;         /* cannot happen after the check */
            g_lines[idx].tag = tag;
            g_lines[idx].valid = 1;
            memset(g_lines[idx].data, 0, CD_LINE_BYTES);
            nb = line_bytes(tag);          /* keep the device's other bytes */
            if (nb > 0)
                memcpy(g_lines[idx].data, g_dev + lstart, nb);
        }

        wstart = (off > lstart) ? off : lstart;
        wend = (end < lstart + (unsigned long)CD_LINE_BYTES)
                   ? end : lstart + (unsigned long)CD_LINE_BYTES;
        if (wend > wstart)
            memcpy(g_lines[idx].data + (wstart - lstart),
                   (const unsigned char *)src + (wstart - off),
                   (size_t)(wend - wstart));
    }
    return (long)len;
}

long cd_flush(void)
{
    cd_done_fn fns[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int nreq = 0;
    long nlines = 0;
    int i;

    if (!have_device())
        return -CD_EFAULT;

    /* 1. Write every dirty line back to device memory. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid) {
            unsigned long start = g_lines[i].tag * (unsigned long)CD_LINE_BYTES;
            size_t nb = line_bytes(g_lines[i].tag);
            if (nb > 0)
                memcpy(g_dev + start, g_lines[i].data, nb);
            g_lines[i].valid = 0;
            nlines++;
        }
    }

    /* 2. Take the set of requests pending when the flush started, release the
     *    table, then run the callbacks. A request submitted from inside a
     *    callback therefore lands in a free slot and is completed later. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            ids[nreq] = i;
            fns[nreq] = g_reqs[i].fn;
            args[nreq] = g_reqs[i].arg;
            nreq++;
            g_reqs[i].used = 0;
            g_reqs[i].fn = NULL;
            g_reqs[i].arg = NULL;
        }
    }
    for (i = 0; i < nreq; i++)
        if (fns[i] != NULL)
            fns[i](ids[i], args[i]);

    return nlines;
}

/* ---- registers ---------------------------------------------------------- */

long cd_reg_write(int reg, unsigned long value)
{
    if (!have_device())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    if (value > CD_U32_MAX)
        return -CD_EINVAL;                 /* the register cannot hold it */
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!have_device())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)g_regs[reg];
}

/* ---- requests ----------------------------------------------------------- */

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            g_reqs[i].used = 1;
            return i;
        }
    }
    return -1;
}

/* ---- queries ------------------------------------------------------------ */

int cd_dirty_lines(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid)
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (g_reqs[i].used)
            n++;
    return n;
}
