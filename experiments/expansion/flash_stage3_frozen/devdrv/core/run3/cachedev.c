#include "cachedev.h"

#include <string.h>

/*
 * Block cache + 32-bit register layer for a simulated device.
 *
 * The cache keeps only dirty lines (lines the driver has written and not yet
 * flushed). Each line is held whole; a partial-line write read-for-ownership
 * copies the device's current bytes into the line before the written bytes are
 * overlaid. Reads never populate the cache, so a device-side DMA write is
 * immediately visible for every line that is not dirty.
 */

typedef struct {
    int dirty;                     /* line holds driver data not yet written back */
    unsigned long blk;             /* line index (byte offset / CD_LINE_BYTES)   */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

typedef struct {
    int used;                      /* slot holds a submitted, unfinished request */
    int claimed;                   /* already taken into an in-progress flush    */
    unsigned long seq;             /* submission order                           */
    cd_done_fn fn;
    void *arg;
} cd_req;

static cd_line g_lines[CD_MAX_LINES];
static cd_req g_reqs[CD_MAX_REQUESTS];
static unsigned long g_seq;

static unsigned char *g_dev;
static unsigned long g_dev_size;
static unsigned long g_regs[CD_REG_BLKNO + 1];

static int dev_ok(void)
{
    return g_dev != NULL && g_dev_size != 0;
}

static unsigned long line_bytes(unsigned long blk)
{
    unsigned long rem = g_dev_size - blk * CD_LINE_BYTES;
    return rem < CD_LINE_BYTES ? rem : CD_LINE_BYTES;
}

/* Index of the cached (dirty) line for blk, or -1. */
static int find_line(unsigned long blk)
{
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].dirty && g_lines[i].blk == blk)
            return i;
    return -1;
}

/* Write one cached line back to the device (without dropping it). */
static void write_back(int slot)
{
    unsigned long start = g_lines[slot].blk * CD_LINE_BYTES;
    memcpy(g_dev + start, g_lines[slot].data, line_bytes(g_lines[slot].blk));
}

/*
 * Obtain a cache slot for blk, evicting a dirty line if the table is full.
 * Returns the slot index; the slot is marked dirty with blk selected but its
 * data is not yet valid (the caller performs read-for-ownership).
 */
static int acquire_line(unsigned long blk)
{
    int slot = -1;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].dirty) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        /* No free line: flush the lowest-numbered dirty line to make room.
         * Its data reaches the device, so nothing written is lost. */
        int victim = 0;
        for (int i = 1; i < CD_MAX_LINES; i++)
            if (g_lines[i].blk < g_lines[victim].blk)
                victim = i;
        write_back(victim);
        g_lines[victim].dirty = 0;
        slot = victim;
    }
    g_lines[slot].blk = blk;
    return slot;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    g_dev = dev_mem;
    g_dev_size = (unsigned long)dev_size;
    memset(g_lines, 0, sizeof g_lines);
    memset(g_reqs, 0, sizeof g_reqs);
    memset(g_regs, 0, sizeof g_regs);
    g_seq = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;

    if (!dev_ok())
        return -CD_EFAULT;
    if (off > g_dev_size || len > g_dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long blk = pos / CD_LINE_BYTES;
        int slot = find_line(blk);
        if (slot >= 0)
            d[i] = g_lines[slot].data[pos - blk * CD_LINE_BYTES];
        else
            d[i] = g_dev[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long done = 0;

    if (!dev_ok())
        return -CD_EFAULT;
    if (off > g_dev_size || len > g_dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    while (done < len) {
        unsigned long pos = off + done;
        unsigned long blk = pos / CD_LINE_BYTES;
        unsigned long start = blk * CD_LINE_BYTES;
        unsigned long llen = line_bytes(blk);
        unsigned long in_line = pos - start;
        unsigned long n = len - done;

        if (n > llen - in_line)
            n = llen - in_line;

        int slot = find_line(blk);
        if (slot < 0) {
            slot = acquire_line(blk);
            /* Read-for-ownership: the untouched bytes of the line keep the
             * device's current content. */
            memcpy(g_lines[slot].data, g_dev + start, llen);
        }
        memcpy(g_lines[slot].data + in_line, s + done, n);
        g_lines[slot].dirty = 1;
        done += n;
    }
    return (long)len;
}

long cd_flush(void)
{
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int np = 0;
    long flushed = 0;

    if (!dev_ok())
        return -CD_EFAULT;

    /* Take the requests pending at the start of this flush, in submission
     * order, and claim them so a re-entrant flush cannot complete them. */
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        if (g_reqs[i].used && !g_reqs[i].claimed)
            ids[np++] = i;
    for (int a = 1; a < np; a++) {
        int key = ids[a];
        int b = a - 1;
        while (b >= 0 && g_reqs[ids[b]].seq > g_reqs[key].seq) {
            ids[b + 1] = ids[b];
            b--;
        }
        ids[b + 1] = key;
    }
    for (int i = 0; i < np; i++) {
        int id = ids[i];
        fns[i] = g_reqs[id].fn;
        args[i] = g_reqs[id].arg;
        g_reqs[id].claimed = 1;
    }

    /* Write back every dirty line, in ascending line order. */
    for (;;) {
        int best = -1;
        for (int i = 0; i < CD_MAX_LINES; i++) {
            if (!g_lines[i].dirty)
                continue;
            if (best < 0 || g_lines[i].blk < g_lines[best].blk)
                best = i;
        }
        if (best < 0)
            break;
        write_back(best);
        g_lines[best].dirty = 0;
        flushed++;
    }

    /* Complete the batch exactly once each; requests submitted from inside a
     * callback stay pending for a later flush and reuse freed slots. */
    for (int i = 0; i < np; i++) {
        int id = ids[i];
        g_reqs[id].used = 0;
        g_reqs[id].claimed = 0;
        g_reqs[id].fn = NULL;
        g_reqs[id].arg = NULL;
        fns[i](id, args[i]);
    }

    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    /* The register is 32 bits wide; do not rely on hardware truncation. */
    if (value > 0xFFFFFFFFul)
        return -CD_EINVAL;
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)(g_regs[reg] & 0xFFFFFFFFul);
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (fn == NULL)
        return -1;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].used = 1;
            g_reqs[i].claimed = 0;
            g_reqs[i].seq = g_seq++;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;

    if (!dev_ok())
        return 0;
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].dirty)
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;

    if (!dev_ok())
        return 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        if (g_reqs[i].used)
            n++;
    return n;
}
