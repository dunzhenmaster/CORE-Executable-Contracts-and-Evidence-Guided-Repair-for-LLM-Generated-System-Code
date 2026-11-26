/*
 * cachedev.c -- block cache and register layer for a simulated device.
 *
 * Model implemented here (see cachedev.h):
 *
 *   - The cache holds ONLY dirty lines.  A line that is dirtied is captured
 *     whole: the bytes that belong to the device are copied out of device
 *     memory (read-for-ownership) at the moment the line is first dirtied and
 *     then the driver's bytes are overlaid.  Later device (DMA) writes cannot
 *     change what a dirty line reads back, which is exactly the contract in the
 *     header.
 *   - Device memory is touched only by cd_flush(), which writes every dirty
 *     line back and returns how many lines it wrote.
 *   - Registers are 32 bits wide; a value that does not fit is rejected with
 *     -CD_EINVAL instead of being truncated.
 *   - Completion callbacks are completed by cd_flush(), after the write-back,
 *     and only for the requests that were pending when the flush started; the
 *     table is emptied before the callbacks run so that a callback may
 *     re-enter the layer (cd_submit/cd_write/cd_flush) safely.
 *
 * All state lives in fixed tables (no allocation, no threads, no signals).
 */

#include "cachedev.h"

#include <string.h>

/* ------------------------------------------------------------------ state */

typedef struct {
    int valid;                    /* a dirty line occupies this slot */
    unsigned long tag;            /* line index: line * CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_req_t;

#define CD_NREGS ((int)CD_REG_BLKNO + 1)
#define CD_REG_MAX_VALUE 0xFFFFFFFFUL

static unsigned char *g_dev;      /* NULL until cd_init() registers a device */
static size_t g_dev_size;

static cd_line_t g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_NREGS];
static cd_req_t g_reqs[CD_MAX_REQUESTS];

/* ----------------------------------------------------------------- helpers */

static cd_line_t *cd_find_line(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].tag == line)
            return &g_lines[i];
    }
    return NULL;
}

static cd_line_t *cd_alloc_line(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            return &g_lines[i];
    }
    return NULL;
}

static int cd_count_free_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            n++;
    }
    return n;
}

/* Number of bytes of the device that fall inside a line.  The device region
 * need not be a multiple of CD_LINE_BYTES, so the last line may be short: the
 * layer must never read or write device bytes outside [dev, dev + dev_size). */
static unsigned long cd_line_bytes(unsigned long line)
{
    unsigned long start = line * (unsigned long)CD_LINE_BYTES;
    unsigned long n = (unsigned long)CD_LINE_BYTES;

    if (start >= (unsigned long)g_dev_size)
        return 0;
    if (n > (unsigned long)g_dev_size - start)
        n = (unsigned long)g_dev_size - start;
    return n;
}

/* Common cache-path validation.  Returns 0 when the range is usable, or a
 * negative error code.  The order follows the header: a call with no device
 * registered or a range that leaves the device is -CD_EFAULT, a NULL buffer is
 * -CD_EINVAL. */
static long cd_check_range(unsigned long off, const void *buf, unsigned long len)
{
    if (g_dev == NULL)
        return -CD_EFAULT;
    if (off > (unsigned long)g_dev_size)
        return -CD_EFAULT;
    if (len > (unsigned long)g_dev_size - off)
        return -CD_EFAULT;
    if (buf == NULL)
        return -CD_EINVAL;
    return 0;
}

/* -------------------------------------------------------------- public API */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_dev = dev_mem;
    g_dev_size = (dev_mem != NULL) ? dev_size : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].tag = 0;
        memset(g_lines[i].data, 0, sizeof g_lines[i].data);
    }
    for (i = 0; i < CD_NREGS; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned long i;

    {
        long err = cd_check_range(off, dst, len);
        if (err != 0)
            return err;
    }

    for (i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        cd_line_t *ln = cd_find_line(line);

        if (ln != NULL)
            out[i] = ln->data[pos - line * (unsigned long)CD_LINE_BYTES];
        else
            out[i] = g_dev[pos];
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first, last, line, pos;
    int needed = 0;

    {
        long err = cd_check_range(off, src, len);
        if (err != 0)
            return err;
    }
    if (len == 0)
        return 0;

    first = off / (unsigned long)CD_LINE_BYTES;
    last = (off + len - 1) / (unsigned long)CD_LINE_BYTES;

    /* The whole write must be cacheable: count the lines it would newly dirty
     * and make sure the cache has room for them.  Nothing is modified before
     * this check succeeds, so a -CD_ENOSPC answer really leaves the cache
     * unchanged. */
    for (line = first; line <= last; line++) {
        if (cd_find_line(line) == NULL)
            needed++;
    }
    if (needed > cd_count_free_lines())
        return -CD_ENOSPC;

    pos = off;
    for (line = first; line <= last; line++) {
        unsigned long line_off = line * (unsigned long)CD_LINE_BYTES;
        unsigned long nbytes = cd_line_bytes(line);
        unsigned long end = off + len;      /* exclusive, in device bytes */
        unsigned long line_end = line_off + nbytes;
        cd_line_t *ln = cd_find_line(line);

        if (ln == NULL) {
            ln = cd_alloc_line();
            if (ln == NULL)                 /* cannot happen after the count */
                return -CD_ENOSPC;
            ln->valid = 1;
            ln->tag = line;
            /* capture the device's current content of this line ... */
            memcpy(ln->data, g_dev + line_off, nbytes);
            /* ... and zero the tail, which is outside the device. */
            if (nbytes < (unsigned long)CD_LINE_BYTES)
                memset(ln->data + nbytes, 0,
                       (unsigned long)CD_LINE_BYTES - nbytes);
        }

        if (end > line_end)
            end = line_end;
        /* Overlay the driver's bytes; the rest of the line keeps the device's
         * original content. */
        memcpy(ln->data + (pos - line_off), in + (pos - off), end - pos);
        pos = end;
    }

    return (long)len;
}

long cd_flush(void)
{
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    int pending = 0, i, j;
    long written = 0;

    if (g_dev == NULL)
        return -CD_EFAULT;

    /* Dirty lines reach device memory first. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long line_off, nbytes;

        if (!g_lines[i].valid)
            continue;

        line_off = g_lines[i].tag * (unsigned long)CD_LINE_BYTES;
        nbytes = cd_line_bytes(g_lines[i].tag);
        if (nbytes != 0)
            memcpy(g_dev + line_off, g_lines[i].data, nbytes);

        g_lines[i].valid = 0;
        g_lines[i].tag = 0;
        written++;
    }

    /* Snapshot the requests that are pending right now, then release their
     * slots, so a callback that re-enters the layer sees an empty table and any
     * request it submits waits for a later flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        fns[pending] = g_reqs[i].fn;
        args[pending] = g_reqs[i].arg;
        ids[pending] = i;
        pending++;
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }

    for (j = 0; j < pending; j++) {
        if (fns[j] != NULL)
            fns[j](ids[j], args[j]);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < (int)CD_REG_CTRL || reg > (int)CD_REG_BLKNO)
        return -CD_EINVAL;
    if (value > CD_REG_MAX_VALUE)
        return -CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < (int)CD_REG_CTRL || reg > (int)CD_REG_BLKNO)
        return -CD_EINVAL;

    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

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
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid)
            n++;
    }
    return n;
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
