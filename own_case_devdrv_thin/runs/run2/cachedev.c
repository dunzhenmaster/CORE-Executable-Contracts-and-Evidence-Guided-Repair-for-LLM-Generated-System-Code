/*
 * cachedev.c - block cache and register layer for a simulated device.
 *
 * Model notes (see cachedev.h):
 *   - device memory is owned by the caller and may change at any time (DMA), so
 *     the cache only ever holds bytes the driver wrote ("dirty" bytes).  Every
 *     other byte is read straight out of device memory.
 *   - a cache line therefore consists of an owner index, a 64-bit byte mask of
 *     the bytes the driver wrote, and the shadow copy of those bytes.
 *   - lines are never silently evicted: they are released only by cd_flush(),
 *     which writes the masked bytes back to device memory.  A write that would
 *     need a line slot that is not free is refused with -CD_ENOSPC and leaves
 *     the cache untouched (the capacity check runs before any mutation).
 */

#include "cachedev.h"

#include <string.h>

#define CD_REGS 4

typedef struct cd_line {
    long               index;                 /* line number, -1 when free     */
    unsigned long long mask;                  /* bit b: driver wrote byte b    */
    unsigned char      data[CD_LINE_BYTES];   /* last value the driver wrote   */
} cd_line;

typedef struct cd_req {
    cd_done_fn fn;
    void      *arg;
    int        id;
} cd_req;

static unsigned char *g_mem;                     /* registered device memory  */
static unsigned long  g_size;                    /* device size in bytes      */
static int            g_ready;                   /* a device is registered    */

static cd_line        g_lines[CD_MAX_LINES];
static unsigned long  g_regs[CD_REGS];
static cd_req         g_reqs[CD_MAX_REQUESTS];
static int            g_nreqs;                   /* pending request count     */
static int            g_next_id;                 /* request id source         */

/* ---------------------------------------------------------------- helpers */

/* Validate a byte range against the registered device.
 * Returns 0 when the whole range lies inside the device. */
static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (!g_ready)
        return -CD_EFAULT;
    if (off > g_size)
        return -CD_EFAULT;
    if (len > g_size - off)
        return -CD_EFAULT;
    return 0;
}

/* Slot holding line number `idx`, or -1 when the line is not cached. */
static int cd_find_line(long idx)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].index == idx)
            return i;
    }
    return -1;
}

/* Grab a free slot for line `idx`.  Caller must have reserved capacity. */
static int cd_alloc_line(long idx)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].index < 0) {
            g_lines[i].index = idx;
            g_lines[i].mask  = 0;
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------- interface */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem   = dev_mem;
    g_size  = (dev_mem != NULL) ? (unsigned long)dev_size : 0;
    g_ready = (dev_mem != NULL) ? 1 : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].index = -1;
        g_lines[i].mask  = 0ULL;
        memset(g_lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_REGS; i++)
        g_regs[i] = 0UL;

    g_nreqs   = 0;
    g_next_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned long  i;
    int            rc;

    if (dst == NULL)
        return -CD_EINVAL;
    rc = cd_range_ok(off, len);
    if (rc != 0)
        return rc;
    if (len == 0)
        return 0;

    for (i = 0; i < len; i++) {
        unsigned long o    = off + i;
        int           slot = cd_find_line((long)(o / CD_LINE_BYTES));
        int           bit  = (int)(o % CD_LINE_BYTES);

        if (slot >= 0 && (g_lines[slot].mask & (1ULL << bit)))
            out[i] = g_lines[slot].data[bit];   /* driver's unflushed value */
        else
            out[i] = g_mem[o];                  /* current device content   */
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long        i;
    long                 first, last, li;
    int                  free_slots, rc;

    if (src == NULL)
        return -CD_EINVAL;
    rc = cd_range_ok(off, len);
    if (rc != 0)
        return rc;
    if (len == 0)
        return 0;

    first = (long)(off / CD_LINE_BYTES);
    last  = (long)((off + len - 1) / CD_LINE_BYTES);

    /* Capacity check first: nothing is mutated unless the whole write fits. */
    free_slots = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].index < 0)
            free_slots++;
    }
    for (li = first; li <= last; li++) {
        if (cd_find_line(li) < 0) {
            if (free_slots == 0)
                return -CD_ENOSPC;
            free_slots--;
        }
    }

    /* Commit: make sure every touched line has a slot, then record bytes. */
    for (li = first; li <= last; li++) {
        if (cd_find_line(li) < 0) {
            if (cd_alloc_line(li) < 0)
                return -CD_ENOSPC;   /* unreachable: reserved above */
        }
    }
    for (i = 0; i < len; i++) {
        unsigned long o    = off + i;
        int           slot = cd_find_line((long)(o / CD_LINE_BYTES));
        int           bit  = (int)(o % CD_LINE_BYTES);

        g_lines[slot].data[bit] = in[i];
        g_lines[slot].mask |= 1ULL << bit;
    }
    return (long)len;
}

long cd_flush(void)
{
    cd_req snapshot[CD_MAX_REQUESTS];
    int    nsnap, i;

    if (!g_ready)
        return -CD_EFAULT;

    /* Write back only the bytes the driver owns; other device bytes are
     * authoritative in device memory and are never overwritten. */
    long lines_written = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_line *line = &g_lines[i];
        unsigned long base;
        int bit;

        if (line->index < 0 || line->mask == 0ULL)
            continue;

        base = (unsigned long)line->index * CD_LINE_BYTES;
        for (bit = 0; bit < CD_LINE_BYTES; bit++) {
            if (line->mask & (1ULL << bit))
                g_mem[base + (unsigned long)bit] = line->data[bit];
        }

        line->index = -1;
        line->mask  = 0ULL;
        lines_written++;
    }

    /* Complete exactly the requests that were pending when the flush started,
     * in submission order.  The table is drained before the first callback so
     * requests submitted from a callback wait for a later flush. */
    nsnap = g_nreqs;
    for (i = 0; i < nsnap; i++)
        snapshot[i] = g_reqs[i];
    g_nreqs = 0;

    for (i = 0; i < nsnap; i++)
        snapshot[i].fn(snapshot[i].id, snapshot[i].arg);

    return lines_written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!g_ready)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_REGS)
        return -CD_EINVAL;

    g_regs[reg] = value & 0xFFFFFFFFUL;   /* hardware truncates to 32 bits */
    return 0;
}

long cd_reg_read(int reg)
{
    if (!g_ready)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_REGS)
        return -CD_EINVAL;

    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int id;

    if (fn == NULL)
        return -1;
    if (g_nreqs >= CD_MAX_REQUESTS)
        return -1;

    id = g_next_id++;
    g_reqs[g_nreqs].fn  = fn;
    g_reqs[g_nreqs].arg = arg;
    g_reqs[g_nreqs].id  = id;
    g_nreqs++;
    return id;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].index >= 0 && g_lines[i].mask != 0ULL)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    return g_nreqs;
}
