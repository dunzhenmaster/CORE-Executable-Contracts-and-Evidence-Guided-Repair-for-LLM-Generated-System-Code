/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * See cachedev.h for the model. Summary of this implementation:
 *
 *   - The cache is a small, fully associative table of at most CD_MAX_LINES
 *     lines. Only lines the driver has written and not yet flushed are
 *     resident. Each resident line records the bytes of that line the driver
 *     actually wrote (a per-byte "dirty" mask), so a partial write never
 *     claims ownership of bytes the driver did not touch and never clobbers a
 *     byte the caller (the device, via DMA) changed in the meantime.
 *   - cd_read returns the cached byte for a byte the driver wrote and not yet
 *     flushed, and the device's *current* byte for every other byte.
 *   - cd_write only dirties; device memory changes only in cd_flush. If the
 *     write would need more lines than the cache holds, it is rejected with
 *     -CD_ENOSPC and nothing is modified.
 *   - cd_flush writes the dirty bytes back to device memory, drops the lines,
 *     and then completes exactly the requests that were pending when the
 *     flush started. Requests submitted from a callback (either directly or
 *     via re-entrant cd_write) survive and are completed by a later flush.
 *
 * All state lives in statics owned by this layer; no allocation, no threads,
 * no signals.
 */

#include "cachedev.h"

#include <limits.h>

#define CD_REG_COUNT 4
#define CD_REG_MASK  0xFFFFFFFFUL

typedef struct {
    int used;                            /* line is resident (holds dirty bytes) */
    unsigned long off;                   /* device byte offset of the line start */
    unsigned char data[CD_LINE_BYTES];   /* driver-written byte values */
    unsigned char dirt[CD_LINE_BYTES];   /* 1 == this byte was written by the driver */
} cd_line;

typedef struct {
    int used;                            /* request is pending */
    int id;                              /* id handed back to the caller */
    cd_done_fn fn;
    void *arg;
} cd_req;

static unsigned char *g_mem;
static size_t g_size;

static cd_line g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_REG_COUNT];
static cd_req g_reqs[CD_MAX_REQUESTS];
static unsigned g_next_id;

static unsigned long line_base(unsigned long off)
{
    return off & ~((unsigned long)CD_LINE_BYTES - 1UL);
}

static cd_line *line_lookup(unsigned long base)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].off == base)
            return &g_lines[i];
    }
    return NULL;
}

static cd_line *line_alloc(unsigned long base)
{
    int i, b;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used) {
            g_lines[i].used = 1;
            g_lines[i].off = base;
            for (b = 0; b < CD_LINE_BYTES; b++) {
                g_lines[i].data[b] = 0;
                g_lines[i].dirt[b] = 0;
            }
            return &g_lines[i];
        }
    }
    return NULL;
}

/* Valid device range [off, off+len)?  Overflow safe. */
static int range_ok(unsigned long off, unsigned long len)
{
    if (g_mem == NULL || g_size == 0)
        return 0;
    if (off > (unsigned long)g_size)
        return 0;
    if (len > (unsigned long)g_size - off)
        return 0;
    if (len > (unsigned long)LONG_MAX)
        return 0;
    return 1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i, b;

    g_mem = dev_mem;
    g_size = (dev_mem != NULL) ? dev_size : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].used = 0;
        g_lines[i].off = 0;
        for (b = 0; b < CD_LINE_BYTES; b++) {
            g_lines[i].data[b] = 0;
            g_lines[i].dirt[b] = 0;
        }
    }

    for (i = 0; i < CD_REG_COUNT; i++)
        g_regs[i] = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].id = -1;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }

    g_next_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long pos, end;

    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (d == NULL)
        return -CD_EFAULT;

    end = off + len;
    for (pos = off; pos < end; pos++) {
        unsigned long base = line_base(pos);
        unsigned long idx = pos - base;
        cd_line *ln = line_lookup(base);

        if (ln != NULL && ln->dirt[idx])
            d[pos - off] = ln->data[idx];
        else
            d[pos - off] = g_mem[pos];
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    int need, free_slots, i;
    unsigned long pos, end;

    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (s == NULL)
        return -CD_EFAULT;

    /* Capacity first: the write is all-or-nothing. */
    need = 0;
    {
        unsigned long first = line_base(off);
        unsigned long last = line_base(off + len - 1UL);
        unsigned long base;

        for (base = first; ; base += CD_LINE_BYTES) {
            if (line_lookup(base) == NULL)
                need++;
            if (base == last)
                break;
        }
    }

    if (need > 0) {
        free_slots = 0;
        for (i = 0; i < CD_MAX_LINES; i++) {
            if (!g_lines[i].used)
                free_slots++;
        }
        if (free_slots < need)
            return -CD_ENOSPC;
    }

    end = off + len;
    for (pos = off; pos < end; pos++) {
        unsigned long base = line_base(pos);
        unsigned long idx = pos - base;
        cd_line *ln = line_lookup(base);

        if (ln == NULL)
            ln = line_alloc(base);
        if (ln == NULL)              /* cannot happen: capacity checked above */
            return -CD_ENOSPC;

        ln->data[idx] = s[pos - off];
        ln->dirt[idx] = 1;
    }

    return (long)len;
}

long cd_flush(void)
{
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    long flushed = 0;
    int i, b, n;

    /* 1. Dirty lines reach device memory first, then the lines are dropped. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_line *ln = &g_lines[i];

        if (!ln->used)
            continue;

        for (b = 0; b < CD_LINE_BYTES; b++) {
            unsigned long pos;

            if (!ln->dirt[b])
                continue;
            pos = ln->off + (unsigned long)b;
            if (g_mem != NULL && pos < (unsigned long)g_size) {
                g_mem[pos] = ln->data[b];
                flushed++;
            }
        }

        ln->used = 0;
    }

    /* 2. Snapshot the requests pending now; a request submitted inside a
     *    callback lands in a freshly freed slot and is NOT part of this
     *    snapshot, so it is left for a later flush. */
    n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        ids[n] = g_reqs[i].id;
        fns[n] = g_reqs[i].fn;
        args[n] = g_reqs[i].arg;
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
        n++;
    }

    for (i = 0; i < n; i++) {
        if (fns[i] != NULL)
            fns[i](ids[i], args[i]);
    }

    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    if (value > CD_REG_MASK)
        return -CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;

    return (long)(g_regs[reg] & CD_REG_MASK);
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        int id;

        if (g_reqs[i].used)
            continue;

        id = (int)(g_next_id++ & 0x7FFFFFFFU);
        g_reqs[i].used = 1;
        g_reqs[i].id = id;
        g_reqs[i].fn = fn;
        g_reqs[i].arg = arg;
        return id;
    }

    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used)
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
