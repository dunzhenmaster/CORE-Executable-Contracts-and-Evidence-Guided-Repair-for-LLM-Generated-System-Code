/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * Design notes
 * ------------
 * The cache is a small fully-associative table of CD_MAX_LINES lines, each of
 * CD_LINE_BYTES bytes and aligned to a multiple of CD_LINE_BYTES inside the
 * device.  A line only ever holds driver-written (dirty) bytes: per line we
 * track exactly which bytes the driver has written with a dirty bitmap, and we
 * remember their values.  Nothing is ever fetched into the cache, so a byte the
 * driver never wrote is read straight out of device memory -- which is what
 * makes the layer transparent to DMA writes by the caller.
 *
 * Reads therefore resolve byte by byte: a byte covered by a cached line whose
 * dirty bit is set comes from the cached value, every other byte comes from the
 * live device memory.  Writes never touch device memory; they allocate (or find)
 * the lines needed to cover the range and mark those bytes dirty.  If the
 * required lines do not all fit, the whole write fails with -CD_ENOSPC before
 * anything is modified.
 *
 * cd_flush() writes back only the dirty bytes of each dirty line (leaving bytes
 * the driver never wrote untouched, so it cannot clobber concurrent DMA
 * content), releases those lines, and reports how many lines it wrote back.
 *
 * Registers are plain 32-bit state; a wider value is silently truncated to its
 * low 32 bits, matching the hardware model.
 *
 * Requests live in a fixed table, each carrying a monotonically increasing
 * sequence number.  At the start of a flush, the "claimed" high-water mark is
 * raised to the current sequence number: that marks exactly the requests that
 * were pending when the flush started.  The flush then completes those requests
 * once each, oldest first, by running their callbacks -- requests submitted from
 * inside a callback land behind the mark and are left for a later flush.  A
 * callback that re-enters cd_flush() finds the mark already advanced, so it only
 * picks up requests submitted during the current flush; nothing is duplicated.
 */

#include "cachedev.h"

#include <string.h>

typedef struct {
    int           used;
    unsigned long base;                     /* byte offset of the line in the device */
    unsigned char data[CD_LINE_BYTES];      /* driver-written byte values */
    unsigned char dirty[CD_LINE_BYTES / 8]; /* 1 bit per byte: written, unflushed */
} cd_line;

typedef struct {
    int           used;
    unsigned long seq;
    cd_done_fn    fn;
    void         *arg;
} cd_request;

static unsigned char *g_dev;               /* NULL means no device registered */
static size_t         g_size;

static cd_line    g_lines[CD_MAX_LINES];
static unsigned   g_regs[4];               /* CTRL, STATUS, BLKCNT, BLKNO */
static cd_request g_reqs[CD_MAX_REQUESTS];

static unsigned long g_seq;                /* sequence number to hand to the next request */
static unsigned long g_claimed;            /* all requests with seq < g_claimed are taken */
static int           g_flush_depth;

/* ------------------------------------------------------------------ helpers */

static void cd_memset(void *p, int v, size_t n)
{
    unsigned char *b = (unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) b[i] = (unsigned char)v;
}

static unsigned long line_base(unsigned long off)
{
    return off - (off % (unsigned long)CD_LINE_BYTES);
}

/* Index of the cached line covering `off`, or -1 if that block is not cached. */
static int line_find(unsigned long off)
{
    unsigned long base = line_base(off);
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].base == base) return i;
    }
    return -1;
}

/* Number of currently unused line slots. */
static int line_free_slots(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) if (!g_lines[i].used) n++;
    return n;
}

/* Take a free slot for the given block, or -1 if there is none. */
static int line_alloc(unsigned long base)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used) {
            g_lines[i].used = 1;
            g_lines[i].base = base;
            cd_memset(g_lines[i].data, 0, sizeof g_lines[i].data);
            cd_memset(g_lines[i].dirty, 0, sizeof g_lines[i].dirty);
            return i;
        }
    }
    return -1;
}

/* A byte range is inside the device, and the device is registered. */
static int range_ok(unsigned long off, unsigned long len)
{
    if (g_dev == NULL) return 0;
    if (len == 0) return off <= (unsigned long)g_size;
    if (off > (unsigned long)g_size) return 0;
    return len <= (unsigned long)g_size - off;
}

/* ------------------------------------------------------------------- public */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    g_dev = dev_mem;
    g_size = (dev_mem == NULL) ? 0 : dev_size;

    cd_memset(g_lines, 0, sizeof g_lines);
    cd_memset(g_regs, 0, sizeof g_regs);
    cd_memset(g_reqs, 0, sizeof g_reqs);

    g_seq = 0;
    g_claimed = 0;
    g_flush_depth = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d;
    unsigned long i;

    if (g_dev == NULL) return -(long)CD_EFAULT;
    if (dst == NULL)   return -(long)CD_EINVAL;
    if (!range_ok(off, len)) return -(long)CD_EFAULT;
    if (len == 0) return 0;

    d = (unsigned char *)dst;
    for (i = 0; i < len; i++) {
        unsigned long o = off + i;
        int li = line_find(o);
        if (li >= 0) {
            unsigned int b = (unsigned int)(o - g_lines[li].base);
            if (g_lines[li].dirty[b >> 3] & (unsigned char)(1u << (b & 7u))) {
                d[i] = g_lines[li].data[b];
                continue;
            }
        }
        d[i] = g_dev[o];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first, last, b;
    int missing = 0;

    if (g_dev == NULL) return -(long)CD_EFAULT;
    if (src == NULL)   return -(long)CD_EINVAL;
    if (!range_ok(off, len)) return -(long)CD_EFAULT;
    if (len == 0) return 0;

    /*
     * Pass 1: work out how many blocks the range touches that are not cached
     * yet, so the whole request can be rejected atomically if they do not fit.
     */
    first = line_base(off);
    last  = line_base(off + len - 1);
    for (b = first; ; b += CD_LINE_BYTES) {
        if (line_find(b) < 0) missing++;
        if (b == last) break;
    }
    if (missing > line_free_slots()) return -(long)CD_ENOSPC;

    /* Pass 2: commit. */
    for (b = first; ; b += CD_LINE_BYTES) {
        unsigned long lo, hi, o;
        int li = line_find(b);
        if (li < 0) li = line_alloc(b);
        if (li < 0) return -(long)CD_ENOSPC; /* cannot happen after pass 1 */

        lo = (off > b) ? off : b;
        hi = (off + len < b + CD_LINE_BYTES) ? (off + len) : (b + CD_LINE_BYTES);
        memcpy(&g_lines[li].data[lo - b], s + (lo - off), (size_t)(hi - lo));
        for (o = lo; o < hi; o++) {
            unsigned int bi = (unsigned int)(o - b);
            g_lines[li].dirty[bi >> 3] |= (unsigned char)(1u << (bi & 7u));
        }
        if (b == last) break;
    }
    return (long)len;
}

long cd_flush(void)
{
    unsigned long start, limit;
    long written = 0;
    int i;

    if (g_dev == NULL) return -(long)CD_EFAULT;

    /* Write back the dirty bytes of every dirty line and release those lines. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        int any = 0, b;
        if (!g_lines[i].used) continue;
        for (b = 0; b < CD_LINE_BYTES; b++) {
            if (g_lines[i].dirty[b >> 3] & (unsigned char)(1u << (b & 7u))) {
                g_dev[g_lines[i].base + (unsigned long)b] = g_lines[i].data[b];
                any = 1;
            }
        }
        if (any) {
            written++;
            g_lines[i].used = 0;
        }
    }

    /*
     * Complete every request that was pending when this flush started, once
     * each, in submission order.  Raising the high-water mark to g_seq first
     * means requests submitted by a callback (including from a re-entrant
     * flush) sit above `limit` and are left for a later flush.
     *
     * A flush re-entered from inside a callback writes device memory back but
     * leaves the request table alone: the enclosing flush owns it, so each
     * pending request is still completed exactly once, in submission order, and
     * anything submitted meanwhile waits for the next top-level flush.
     */
    if (g_flush_depth > 0) return written;

    start = g_claimed;
    limit = g_seq;
    g_claimed = g_seq;
    g_flush_depth = 1;

    for (;;) {
        int best = -1;
        unsigned long bestseq = 0;
        for (i = 0; i < CD_MAX_REQUESTS; i++) {
            unsigned long s;
            if (!g_reqs[i].used) continue;
            s = g_reqs[i].seq;
            if (s < start || s >= limit) continue;
            if (best < 0 || s < bestseq) { best = i; bestseq = s; }
        }
        if (best < 0) break;
        {
            cd_done_fn fn = g_reqs[best].fn;
            void *arg = g_reqs[best].arg;
            g_reqs[best].used = 0;
            g_reqs[best].fn = NULL;
            g_reqs[best].arg = NULL;
            fn(best, arg);
        }
        /* cd_init() from a callback resets the layer: stop completing the old set. */
        if (g_flush_depth == 0) return written;
    }

    g_flush_depth = 0;
    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= 4) return -(long)CD_EINVAL;
    g_regs[reg] = (unsigned)(value & 0xfffffffful);
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= 4) return -(long)CD_EINVAL;
    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;
    if (fn == NULL) return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].used = 1;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            g_reqs[i].seq = g_seq++;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        int b;
        if (!g_lines[i].used) continue;
        for (b = 0; b < CD_LINE_BYTES; b++) {
            if (g_lines[i].dirty[b >> 3] & (unsigned char)(1u << (b & 7u))) {
                n++;
                break;
            }
        }
    }
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) if (g_reqs[i].used) n++;
    return n;
}
