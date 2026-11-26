/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * The cache holds only dirty lines: a line is resident exactly while the driver
 * has written to it and has not yet flushed.  A clean line is not cached at all,
 * so every read of a clean byte goes straight to the device's memory (which the
 * caller may be changing underneath us with a DMA write).  Nothing here writes
 * device memory except cd_flush().
 *
 * All state lives in the fixed tables below; no allocation, no threads, no
 * signals.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NREGS (CD_REG_BLKNO + 1)

typedef struct {
    int           used;                    /* 1 while the line is dirty */
    long          line;                     /* device line index (off / LINE_BYTES) */
    unsigned char data[CD_LINE_BYTES];      /* full line image, device content + edits */
} cd_slot_t;

typedef struct {
    int        used;
    int        id;
    cd_done_fn fn;
    void      *arg;
} cd_req_t;

static unsigned char *g_mem;
static unsigned long  g_mem_size;

static cd_slot_t g_slots[CD_MAX_LINES];
static cd_req_t  g_reqs[CD_MAX_REQUESTS];
static unsigned int g_regs[CD_NREGS];

static int g_next_id;

/* ------------------------------------------------------------------ helpers */

/* Number of bytes of "line" that actually live inside the device. */
static unsigned long cd_line_bytes(long line)
{
    unsigned long base = (unsigned long)line * (unsigned long)CD_LINE_BYTES;
    unsigned long n = CD_LINE_BYTES;

    if (base >= g_mem_size)
        return 0;
    if (n > g_mem_size - base)
        n = g_mem_size - base;
    return n;
}

/* 0 if [off, off+len) is inside the device, else -CD_EFAULT. */
static long cd_check_range(unsigned long off, unsigned long len)
{
    if (g_mem == NULL)
        return -CD_EFAULT;
    if (off > g_mem_size)
        return -CD_EFAULT;
    if (len > g_mem_size - off)
        return -CD_EFAULT;
    return 0;
}

static int cd_slot_find(long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_slots[i].used && g_slots[i].line == line)
            return i;
    return -1;
}

static int cd_slot_count_free(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (!g_slots[i].used)
            n++;
    return n;
}

/*
 * Return the slot holding "line", reserving one if needed.  A fresh slot is
 * filled from device memory first, so flushing the line back later restores the
 * bytes of that line the driver never touched.
 */
static int cd_slot_touch(long line)
{
    int i, idx = cd_slot_find(line);
    unsigned long n;

    if (idx >= 0)
        return idx;

    idx = -1;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (!g_slots[i].used) {
            idx = i;
            break;
        }
    if (idx < 0)
        return -1;

    n = cd_line_bytes(line);
    if (n > 0)
        memcpy(g_slots[idx].data, g_mem + (unsigned long)line * CD_LINE_BYTES, (size_t)n);
    if (n < CD_LINE_BYTES)
        memset(g_slots[idx].data + n, 0, (size_t)(CD_LINE_BYTES - n));

    g_slots[idx].used = 1;
    g_slots[idx].line = line;
    return idx;
}

/* --------------------------------------------------------------- public API */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem = dev_mem;
    g_mem_size = (unsigned long)dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_slots[i].used = 0;
        g_slots[i].line = -1;
        memset(g_slots[i].data, 0, sizeof g_slots[i].data);
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].id = -1;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
    for (i = 0; i < CD_NREGS; i++)
        g_regs[i] = 0;

    g_next_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long o, remaining;
    long rc;

    if (len == 0)
        return 0;
    if (d == NULL)
        return -CD_EINVAL;
    rc = cd_check_range(off, len);
    if (rc < 0)
        return rc;

    o = off;
    remaining = len;
    while (remaining > 0) {
        long line = (long)(o / CD_LINE_BYTES);
        unsigned long in_line = o % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int idx;

        if (chunk > remaining)
            chunk = remaining;

        idx = cd_slot_find(line);
        if (idx >= 0)
            memcpy(d, g_slots[idx].data + in_line, (size_t)chunk);  /* dirty wins */
        else
            memcpy(d, g_mem + o, (size_t)chunk);                    /* device value */

        d += chunk;
        o += chunk;
        remaining -= chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long line, first, last, o, remaining;
    int needed = 0;
    long rc;

    if (len == 0)
        return 0;
    if (s == NULL)
        return -CD_EINVAL;
    rc = cd_check_range(off, len);
    if (rc < 0)
        return rc;

    /*
     * A write only dirties lines, so it must not be half applied: work out up
     * front whether the table can take every line the range touches, and refuse
     * the whole write if it cannot.
     */
    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;
    for (line = first; line <= last; line++)
        if (cd_slot_find((long)line) < 0)
            needed++;
    if (needed > cd_slot_count_free())
        return -CD_ENOSPC;

    o = off;
    remaining = len;
    while (remaining > 0) {
        long ln = (long)(o / CD_LINE_BYTES);
        unsigned long in_line = o % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int idx;

        if (chunk > remaining)
            chunk = remaining;

        idx = cd_slot_touch(ln);
        if (idx < 0)
            return -CD_ENOSPC;
        memcpy(g_slots[idx].data + in_line, s, (size_t)chunk);

        s += chunk;
        o += chunk;
        remaining -= chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    cd_req_t snap[CD_MAX_REQUESTS];   /* stack copy: survives re-entrant callbacks */
    int nsnap = 0;
    int i, j;

    if (g_mem == NULL)
        return -CD_EFAULT;

    /*
     * Claim the requests that are pending right now; they are what this flush
     * completes.  Requests submitted from a callback land in the table after
     * this snapshot and so belong to a later flush.
     */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        snap[nsnap] = g_reqs[i];
        nsnap++;
        g_reqs[i].used = 0;
        g_reqs[i].id = -1;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }

    /* Keep submission order (ids are handed out in increasing order). */
    for (i = 1; i < nsnap; i++) {
        cd_req_t tmp = snap[i];
        for (j = i - 1; j >= 0 && snap[j].id > tmp.id; j--)
            snap[j + 1] = snap[j];
        snap[j + 1] = tmp;
    }

    /* Write every dirty line to device memory and drop it from the cache. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long n;

        if (!g_slots[i].used)
            continue;
        n = cd_line_bytes(g_slots[i].line);
        if (n > 0)
            memcpy(g_mem + (unsigned long)g_slots[i].line * CD_LINE_BYTES,
                   g_slots[i].data, (size_t)n);
        g_slots[i].used = 0;
        g_slots[i].line = -1;
    }

    /* The dirty lines are in device memory; complete the claimed requests. */
    for (i = 0; i < nsnap; i++)
        if (snap[i].fn != NULL)
            snap[i].fn(snap[i].id, snap[i].arg);

    return 0;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    /* Registers are 32 bits wide.  The hardware would truncate a wider value
     * silently, so reject it here instead. */
    if (value > 0xffffffffUL)
        return -CD_EINVAL;
    g_regs[reg] = (unsigned int)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].used = 1;
            g_reqs[i].id = g_next_id++;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            return g_reqs[i].id;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_slots[i].used)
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
