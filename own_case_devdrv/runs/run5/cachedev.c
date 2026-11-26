/*
 * cachedev.c - write-back block cache + 32-bit register layer in front of a
 * simulated device.  See cachedev.h for the contract.
 *
 * Model implemented here:
 *   - The cache holds ONLY dirty lines.  A line becomes dirty on its first
 *     cd_write; at that moment the whole line is snapshotted out of device
 *     memory (read-modify-write) and the written bytes are patched in.  From
 *     then on cd_read serves the cached byte for EVERY byte of that line,
 *     ignoring any later device (DMA) change, exactly as the header requires.
 *   - Device memory is touched only by cd_flush(), which writes the cached
 *     snapshots back and reports how many lines it wrote back.
 *
 * All bookkeeping lives in the statics below: no allocator, no threads.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NREGS 4

typedef struct {
    int used;                            /* slot in use (line is dirty) */
    unsigned long line;                  /* line index = byte offset / 64 */
    unsigned char data[CD_LINE_BYTES];   /* whole-line snapshot */
} cd_cache_line;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *g_dev;             /* device memory, NULL when none */
static size_t g_dev_size;

static cd_cache_line g_cache[CD_MAX_LINES];
static cd_request g_requests[CD_MAX_REQUESTS];
static unsigned long g_regs[CD_NREGS];

/* ------------------------------------------------------------------ utils */

static int cd_online(void)
{
    return g_dev != NULL && g_dev_size > 0;
}

/* Number of bytes of `line` that actually live inside the device. */
static size_t cd_line_bytes(unsigned long line)
{
    unsigned long start = line * (unsigned long)CD_LINE_BYTES;
    size_t avail;

    if (start >= (unsigned long)g_dev_size)
        return 0;
    avail = g_dev_size - (size_t)start;
    return avail < CD_LINE_BYTES ? avail : (size_t)CD_LINE_BYTES;
}

static int cd_find_line(unsigned long line)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_cache[i].used && g_cache[i].line == line)
            return i;
    }
    return -1;
}

static int cd_alloc_line(void)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_cache[i].used)
            return i;
    }
    return -1;
}

static int cd_count_free_lines(void)
{
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_cache[i].used)
            n++;
    }
    return n;
}

/* An empty range at dev_size is legal; anything past the end is not. */
static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (off > (unsigned long)g_dev_size)
        return 0;
    return len <= (unsigned long)g_dev_size - off;
}

/* ------------------------------------------------------------------- core */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_dev = dev_mem;
    g_dev_size = (dev_mem != NULL) ? dev_size : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_cache[i].used = 0;
        g_cache[i].line = 0;
        memset(g_cache[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_requests[i].used = 0;
        g_requests[i].fn = NULL;
        g_requests[i].arg = NULL;
    }
    for (i = 0; i < CD_NREGS; i++)
        g_regs[i] = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d;
    unsigned long pos, end;

    if (!cd_online())
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    d = (unsigned char *)dst;
    pos = off;
    end = off + len;

    while (pos < end) {
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = line * (unsigned long)CD_LINE_BYTES;
        unsigned long seg_end = lstart + (unsigned long)CD_LINE_BYTES;
        unsigned long n;
        int slot;

        if (seg_end > end)
            seg_end = end;
        n = seg_end - pos;

        slot = cd_find_line(line);
        if (slot >= 0) {
            /* dirty line: the cached snapshot wins for the whole line */
            memcpy(d + (pos - off),
                   g_cache[slot].data + (size_t)(pos - lstart), (size_t)n);
        } else {
            /* clean line: the device's current content */
            memcpy(d + (pos - off), g_dev + pos, (size_t)n);
        }
        pos = seg_end;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s;
    unsigned long pos, end;
    int need = 0;

    if (!cd_online())
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    s = (const unsigned char *)src;
    end = off + len;

    /* Pass 1: how many new lines would this write need?  Refuse as a whole so
     * a failed write leaves the cache untouched. */
    for (pos = off; pos < end; ) {
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = line * (unsigned long)CD_LINE_BYTES;
        unsigned long seg_end = lstart + (unsigned long)CD_LINE_BYTES;

        if (seg_end > end)
            seg_end = end;
        if (cd_find_line(line) < 0)
            need++;
        pos = seg_end;
    }
    if (need > cd_count_free_lines())
        return -CD_ENOSPC;

    /* Pass 2: snapshot each still-clean line, then patch the written bytes in. */
    for (pos = off; pos < end; ) {
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = line * (unsigned long)CD_LINE_BYTES;
        unsigned long seg_end = lstart + (unsigned long)CD_LINE_BYTES;
        int slot;

        if (seg_end > end)
            seg_end = end;

        slot = cd_find_line(line);
        if (slot < 0) {
            size_t nb;
            slot = cd_alloc_line();          /* guaranteed by the check above */
            if (slot < 0)
                return -CD_ENOSPC;
            g_cache[slot].used = 1;
            g_cache[slot].line = line;
            memset(g_cache[slot].data, 0, CD_LINE_BYTES);
            nb = cd_line_bytes(line);
            if (nb > 0)
                memcpy(g_cache[slot].data, g_dev + lstart, nb);
        }
        /* A partial-line write only alters the bytes it names. */
        memcpy(g_cache[slot].data + (size_t)(pos - lstart),
               s + (pos - off), (size_t)(seg_end - pos));
        pos = seg_end;
    }
    return (long)len;
}

long cd_flush(void)
{
    int snap_id[CD_MAX_REQUESTS];
    cd_done_fn snap_fn[CD_MAX_REQUESTS];
    void *snap_arg[CD_MAX_REQUESTS];
    int n = 0;
    int i;
    long written = 0;

    if (!cd_online())
        return -CD_EFAULT;

    /* Freeze the set of requests pending as this flush starts. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used) {
            snap_id[n] = i;
            snap_fn[n] = g_requests[i].fn;
            snap_arg[n] = g_requests[i].arg;
            n++;
        }
    }

    /* Dirty lines reach device memory first. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_cache[i].used) {
            unsigned long lstart = g_cache[i].line * (unsigned long)CD_LINE_BYTES;
            size_t nb = cd_line_bytes(g_cache[i].line);

            if (nb > 0)
                memcpy(g_dev + lstart, g_cache[i].data, nb);
            g_cache[i].used = 0;
            written++;
        }
    }

    /* Release the request slots before any callback runs, so a callback that
     * re-enters cd_submit()/cd_write() gets fresh slots and its work is left
     * for a LATER flush. */
    for (i = 0; i < n; i++)
        g_requests[snap_id[i]].used = 0;

    for (i = 0; i < n; i++)
        snap_fn[i](snap_id[i], snap_arg[i]);

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_online())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    /* 32-bit hardware would silently truncate; the driver must refuse. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_online())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_requests[i].used) {
            g_requests[i].used = 1;
            g_requests[i].fn = fn;
            g_requests[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    if (!cd_online())
        return 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_cache[i].used)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;

    if (!cd_online())
        return 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used)
            n++;
    }
    return n;
}
