/*
 * cachedev.c -- block cache and register layer for a simulated device.
 *
 * Cache model (from cachedev.h):
 *   - The cache holds ONLY dirty lines.  For every byte, cd_read returns the
 *     cached value when the byte's line is dirty, and the device's current byte
 *     otherwise.  cd_write only dirties lines; device memory is written only by
 *     cd_flush().
 *   - Registers are 32 bits wide; a wider value is rejected, never truncated.
 *   - Completion callbacks fire from inside cd_flush(), for every request that
 *     was pending when that flush started.  Callbacks may re-enter the driver.
 *
 * No allocation, threads or signals: all state lives in statics owned by this
 * translation unit.  All pointers returned/handed out point into those statics
 * or into the caller's device region.
 */

#include <string.h>

#include "cachedev.h"

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    int           valid;                  /* line holds dirty bytes            */
    unsigned long base;                   /* device offset, CD_LINE_BYTES aligned */
    unsigned char data[CD_LINE_BYTES];    /* shadow bytes for the whole line   */
} cd_line;

typedef struct {
    int         used;                     /* slot is live                      */
    cd_done_fn  fn;
    void       *arg;
} cd_request;

static unsigned char *cd_dev;             /* device memory owned by the caller */
static size_t         cd_dev_size;

static cd_line    cd_lines[CD_MAX_LINES];
static cd_request cd_reqs[CD_MAX_REQUESTS];
static unsigned long cd_regs[4];          /* CD_REG_CTRL .. CD_REG_BLKNO       */

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static int cd_line_slot_for(unsigned long base) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (cd_lines[i].valid && cd_lines[i].base == base)
            return i;
    return -1;
}

/* Slot of the line containing byte offset `off`, or -1. */
static int cd_line_for_off(unsigned long off) {
    return cd_line_slot_for(off - (off % CD_LINE_BYTES));
}

static int cd_free_line_slots(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (!cd_lines[i].valid)
            n++;
    return n;
}

/* True when [off, off+len) lies inside the device region. */
static int cd_range_ok(unsigned long off, unsigned long len) {
    if (cd_dev == 0 || cd_dev_size == 0)
        return 0;
    if (off > (unsigned long)cd_dev_size)
        return 0;
    if (len > (unsigned long)cd_dev_size - off)
        return 0;
    return 1;
}

/* Bring a fresh dirty line for `base` into the table, seeded with the device's
 * current bytes so that reads of the untouched tail observe device content. */
static int cd_alloc_line(unsigned long base) {
    int i;
    unsigned long in_dev;
    size_t ncopy;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (!cd_lines[i].valid)
            break;
    if (i == CD_MAX_LINES)
        return -1;

    cd_lines[i].valid = 1;
    cd_lines[i].base  = base;

    memset(cd_lines[i].data, 0, CD_LINE_BYTES);
    if (base < (unsigned long)cd_dev_size) {
        in_dev = (unsigned long)cd_dev_size - base;
        ncopy  = (size_t)(in_dev < CD_LINE_BYTES ? in_dev : CD_LINE_BYTES);
        memcpy(cd_lines[i].data, cd_dev + base, ncopy);
    }
    return i;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i;

    cd_dev      = dev_mem;
    cd_dev_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_lines[i].valid = 0;
        cd_lines[i].base  = 0;
        memset(cd_lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        cd_reqs[i].used = 0;
        cd_reqs[i].fn   = 0;
        cd_reqs[i].arg  = 0;
    }
    for (i = 0; i < 4; i++)
        cd_regs[i] = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *out = (unsigned char *)dst;
    unsigned long cur, rem;

    if (len == 0)
        return 0;
    if (dst == 0)
        return -CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    cur = off;
    rem = len;
    while (rem > 0) {
        int slot = cd_line_for_off(cur);
        unsigned long base, line_end, chunk;

        if (slot >= 0) {
            base     = cd_lines[slot].base;
            line_end = base + CD_LINE_BYTES;
            chunk    = line_end - cur;
            if (chunk > rem)
                chunk = rem;
            memcpy(out, cd_lines[slot].data + (size_t)(cur - base), (size_t)chunk);
        } else {
            line_end = (cur - (cur % CD_LINE_BYTES)) + CD_LINE_BYTES;
            chunk    = line_end - cur;
            if (chunk > rem)
                chunk = rem;
            memcpy(out, cd_dev + cur, (size_t)chunk);
        }
        cur += chunk;
        out += chunk;
        rem -= chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first_base, last_base, cur, rem;
    unsigned long need = 0, b;

    if (len == 0)
        return 0;
    if (src == 0)
        return -CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    /* Lines the write would newly occupy; the cache never evicts a dirty line,
     * so a write that does not fit is refused as a whole (device memory may not
     * be written outside cd_flush()). */
    first_base = off - (off % CD_LINE_BYTES);
    last_base  = (off + len - 1) - ((off + len - 1) % CD_LINE_BYTES);
    for (b = first_base; b <= last_base; b += CD_LINE_BYTES)
        if (cd_line_slot_for(b) < 0)
            need++;
    if (need > (unsigned long)cd_free_line_slots())
        return -CD_ENOSPC;

    cur = off;
    rem = len;
    while (rem > 0) {
        int slot = cd_line_for_off(cur);
        unsigned long base, line_end, chunk;

        if (slot < 0) {
            base = cur - (cur % CD_LINE_BYTES);
            slot = cd_alloc_line(base);
            if (slot < 0)
                return -CD_ENOSPC;   /* unreachable after the check above */
        } else {
            base = cd_lines[slot].base;
        }
        line_end = base + CD_LINE_BYTES;
        chunk    = line_end - cur;
        if (chunk > rem)
            chunk = rem;
        memcpy(cd_lines[slot].data + (size_t)(cur - base), in, (size_t)chunk);
        cur += chunk;
        in  += chunk;
        rem -= chunk;
    }
    return (long)len;
}

long cd_flush(void) {
    cd_done_fn   fns[CD_MAX_REQUESTS];
    void        *args[CD_MAX_REQUESTS];
    int          ids[CD_MAX_REQUESTS];
    int          nreq = 0, i;
    long         nlines = 0;

    /* 1. Push every dirty line to device memory and make the cache clean. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_line *ln = &cd_lines[i];
        if (!ln->valid)
            continue;
        if (cd_dev != 0 && ln->base < (unsigned long)cd_dev_size) {
            unsigned long in_dev = (unsigned long)cd_dev_size - ln->base;
            size_t n = (size_t)(in_dev < CD_LINE_BYTES ? in_dev : CD_LINE_BYTES);
            memcpy(cd_dev + ln->base, ln->data, n);
        }
        ln->valid = 0;
        nlines++;
    }

    /* 2. Snapshot exactly the requests pending when this flush started, freeing
     *    their slots first so a callback's own cd_submit() can reuse them and a
     *    nested flush cannot complete a request twice. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used)
            continue;
        cd_reqs[i].used = 0;
        fns[nreq]  = cd_reqs[i].fn;
        args[nreq] = cd_reqs[i].arg;
        ids[nreq]  = i;
        nreq++;
    }

    /* 3. Fire them; a callback may re-enter the driver freely. */
    for (i = 0; i < nreq; i++)
        if (fns[i] != 0)
            fns[i](ids[i], args[i]);

    return nlines;
}

long cd_reg_write(int reg, unsigned long value) {
    if (reg < 0 || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;         /* the register cannot hold it */
    cd_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < 0 || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    int i;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used) {
            cd_reqs[i].used = 1;
            cd_reqs[i].fn   = fn;
            cd_reqs[i].arg  = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (cd_lines[i].valid)
            n++;
    return n;
}

int cd_pending_requests(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (cd_reqs[i].used)
            n++;
    return n;
}
