#include "cachedev.h"

#include <string.h>

/*
 * Block cache and register layer in front of a simulated device.
 *
 * All bookkeeping lives in fixed tables and statics owned by this layer:
 * no system allocator, no threads, no signals/atomics/barriers, no I/O.
 *
 * Cache: write-back, holds ONLY dirty lines.  A dirty line is cached as a
 * whole: when a partial-line write dirties a line, the rest of the line is
 * first filled from device memory so the write changes only its own bytes.
 * Device memory is touched exclusively by cd_flush().
 */

#define CD_NUM_REGS 4

/* ---- device registration ------------------------------------------------- */

static unsigned char *dev_mem;
static size_t dev_size;

static int is_registered(void)
{
    return dev_mem != NULL && dev_size > 0;
}

/* ---- cache line table (fixed) -------------------------------------------- */

typedef struct {
    int dirty;                 /* 1 if the slot holds a dirty line */
    unsigned long line_start;  /* byte offset of the line's first byte */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

static cd_line_t lines[CD_MAX_LINES];

/* ---- device registers (fixed table) -------------------------------------- */

static unsigned long regs[CD_NUM_REGS];

/* ---- request table (fixed) ------------------------------------------------ */

static cd_done_fn req_fn[CD_MAX_REQUESTS];
static void *req_arg[CD_MAX_REQUESTS];
static unsigned char req_pending[CD_MAX_REQUESTS]; /* 0 = free, 1 = pending */

/* ---- helpers -------------------------------------------------------------- */

/* Is [off, off + len) entirely inside the registered device? */
static int bad_range(unsigned long off, unsigned long len)
{
    if (!is_registered())
        return 1;
    if (len > (unsigned long)dev_size)
        return 1;
    if (off > (unsigned long)dev_size - len)
        return 1;
    return 0;
}

/* Index of the dirty line starting at `start`, or -1. */
static int find_line(unsigned long start)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (lines[i].dirty && lines[i].line_start == start)
            return i;
    return -1;
}

/* Copy the device's current content of the line into the slot.  Bytes past
 * the end of the device (a partial final line) are zeroed; they are never
 * readable, and cd_flush() writes back only the in-device bytes. */
static void fill_line(int slot, unsigned long start)
{
    size_t n = 0;

    if (start < (unsigned long)dev_size) {
        n = (size_t)dev_size - (size_t)start;
        if (n > CD_LINE_BYTES)
            n = CD_LINE_BYTES;
        memcpy(lines[slot].data, dev_mem + start, n);
    }
    if (n < CD_LINE_BYTES)
        memset(lines[slot].data + n, 0, CD_LINE_BYTES - n);
}

/* A free cache slot, or -1 if the table is full. */
static int alloc_line(void)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (!lines[i].dirty)
            return i;
    return -1;
}

/* ---- API ------------------------------------------------------------------ */

void cd_init(unsigned char *m, size_t sz)
{
    int i;

    if (m != NULL && sz > 0) {
        dev_mem = m;
        dev_size = sz;
    } else {
        dev_mem = NULL;
        dev_size = 0;
    }

    for (i = 0; i < CD_MAX_LINES; i++) {
        lines[i].dirty = 0;
        lines[i].line_start = 0;
    }
    for (i = 0; i < CD_NUM_REGS; i++)
        regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        req_fn[i] = NULL;
        req_arg[i] = NULL;
        req_pending[i] = 0;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (dst == NULL && len > 0)
        return -CD_EINVAL;
    if (bad_range(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    for (i = 0; i < len; i++) {
        unsigned long a = off + i;
        unsigned long ls = a & ~(unsigned long)(CD_LINE_BYTES - 1);
        int slot = find_line(ls);

        if (slot >= 0)
            d[i] = lines[slot].data[a - ls];
        else
            d[i] = dev_mem[a];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first, last, l, i;
    int need, free_slots, n;

    if (src == NULL && len > 0)
        return -CD_EINVAL;
    if (bad_range(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    /* Phase 1: count the lines that need a fresh slot.  If the table cannot
     * hold them, fail without touching the cache. */
    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;
    need = 0;
    for (l = first; l <= last; l++)
        if (find_line(l * CD_LINE_BYTES) < 0)
            need++;
    free_slots = 0;
    for (n = 0; n < CD_MAX_LINES; n++)
        if (!lines[n].dirty)
            free_slots++;
    if (need > free_slots)
        return -CD_ENOSPC;

    /* Phase 2: cache each touched byte.  A line is filled from device memory
     * first, so a partial-line write leaves the line's other bytes as the
     * device had them. */
    for (i = 0; i < len; i++) {
        unsigned long a = off + i;
        unsigned long ls = a & ~(unsigned long)(CD_LINE_BYTES - 1);
        int slot = find_line(ls);

        if (slot < 0) {
            slot = alloc_line();
            lines[slot].line_start = ls;
            lines[slot].dirty = 1;
            fill_line(slot, ls);
        }
        lines[slot].data[a - ls] = s[i];
    }
    return (long)len;
}

long cd_flush(void)
{
    long wrote = 0;
    int i, cnt, k;
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];

    if (!is_registered())
        return -CD_EFAULT;

    /* Write the dirty lines back; only the bytes inside the device. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].dirty) {
            unsigned long start = lines[i].line_start;
            size_t n = (size_t)dev_size - (size_t)start;

            if (n > CD_LINE_BYTES)
                n = CD_LINE_BYTES;
            memcpy(dev_mem + start, lines[i].data, n);
            lines[i].dirty = 0;
            wrote++;
        }
    }

    /* Complete every request pending when the flush started.  Snapshot and
     * clear the set before invoking, so a callback may re-enter cd_submit()
     * or cd_write() and have the new work handled by a later flush. */
    cnt = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_pending[i]) {
            ids[cnt] = i;
            fns[cnt] = req_fn[i];
            args[cnt] = req_arg[i];
            req_pending[i] = 0;
            cnt++;
        }
    }
    for (k = 0; k < cnt; k++)
        fns[k](ids[k], args[k]);

    return wrote;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!is_registered())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    /* Registers are 32 bits wide: reject instead of truncating. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!is_registered())
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    return (long)regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!req_pending[i]) {
            req_fn[i] = fn;
            req_arg[i] = arg;
            req_pending[i] = 1;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (lines[i].dirty)
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (req_pending[i])
            n++;
    return n;
}
