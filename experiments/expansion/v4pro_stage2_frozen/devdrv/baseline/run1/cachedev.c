/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * The caller owns the device's memory and may write it at any time (a DMA
 * write).  The layer keeps a write-back cache holding ONLY dirty lines and a
 * set of four 32-bit device registers.  All bookkeeping lives in fixed tables
 * or statics owned by this module: no allocation, no threads, no signals.
 */

#include <limits.h>
#include <string.h>

#include "cachedev.h"

/* ------------------------------------------------------------------ */
/* Device state                                                       */
/* ------------------------------------------------------------------ */

static unsigned char *dev_mem;
static size_t          dev_size;

/* ------------------------------------------------------------------ */
/* Dirty-line cache (holds only dirty lines)                          */
/* ------------------------------------------------------------------ */

struct line {
    int           active;
    unsigned long line_no; /* line index = byte offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
};

static struct line lines[CD_MAX_LINES];
static int          dirty_count;
static int          in_flush;

/* ------------------------------------------------------------------ */
/* 32-bit device registers                                            */
/* ------------------------------------------------------------------ */

static unsigned long regs[CD_REG_BLKNO + 1]; /* stored masked to 32 bits */

/* ------------------------------------------------------------------ */
/* Request table                                                      */
/* ------------------------------------------------------------------ */

struct request {
    int        active;
    int        id;
    cd_done_fn fn;
    void      *arg;
};

static struct request reqs[CD_MAX_REQUESTS];
static int              next_id;
static int              pending_count;

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static int device_ok(void)
{
    return dev_mem != NULL && dev_size != 0;
}

/* Return the slot holding the dirty line that contains the byte at `off`,
 * or -1 if that line is not cached. */
static int find_line(unsigned long off)
{
    unsigned long line_no = off / CD_LINE_BYTES;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].active && lines[i].line_no == line_no)
            return i;
    }
    return -1;
}

static int find_free_line(void)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].active)
            return i;
    }
    return -1;
}

static int id_in_use(int id)
{
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].active && reqs[i].id == id)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

void cd_init(unsigned char *dev, size_t size)
{
    dev_mem  = dev;
    dev_size = size;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        lines[i].active  = 0;
        lines[i].line_no = 0;
    }
    dirty_count = 0;
    in_flush    = 0;

    for (int r = 0; r <= CD_REG_BLKNO; r++)
        regs[r] = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        reqs[i].active = 0;
        reqs[i].id     = 0;
        reqs[i].fn     = NULL;
        reqs[i].arg    = NULL;
    }
    next_id       = 0;
    pending_count = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    if (!device_ok())
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    unsigned char *out = (unsigned char *)dst;
    unsigned long done = 0;

    while (done < len) {
        unsigned long pos  = off + done;
        int           slot = find_line(pos);
        unsigned long off_in = pos % CD_LINE_BYTES;
        unsigned long chunk  = CD_LINE_BYTES - off_in;
        if (chunk > len - done)
            chunk = len - done;

        if (slot >= 0) {
            /* Dirty line: the cache wins, even over a newer DMA write. */
            memcpy(out + done, lines[slot].data + off_in, chunk);
        } else {
            memcpy(out + done, dev_mem + pos, chunk);
        }
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    if (!device_ok())
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    unsigned long first_line = off / CD_LINE_BYTES;
    unsigned long last_line  = (off + len - 1) / CD_LINE_BYTES;

    /* Capacity check first: a failed write must leave the cache unchanged. */
    int need = 0;
    for (unsigned long l = first_line; l <= last_line; l++) {
        int hit = 0;
        for (int i = 0; i < CD_MAX_LINES; i++) {
            if (lines[i].active && lines[i].line_no == l) {
                hit = 1;
                break;
            }
        }
        if (!hit)
            need++;
    }
    if (dirty_count + need > CD_MAX_LINES)
        return -CD_ENOSPC;

    const unsigned char *in  = (const unsigned char *)src;
    unsigned long        done = 0;

    while (done < len) {
        unsigned long pos  = off + done;
        unsigned long line_no = pos / CD_LINE_BYTES;
        unsigned long off_in = pos % CD_LINE_BYTES;
        unsigned long chunk  = CD_LINE_BYTES - off_in;
        if (chunk > len - done)
            chunk = len - done;

        int slot = find_line(pos);
        if (slot < 0) {
            slot = find_free_line();
            lines[slot].active  = 1;
            lines[slot].line_no = line_no;

            /* Cache the whole line: seed it from device memory so a partial
             * write leaves the line's other bytes untouched. */
            unsigned long base  = line_no * CD_LINE_BYTES;
            size_t        ncopy = CD_LINE_BYTES;
            if (base >= dev_size) {
                ncopy = 0;
            } else if (dev_size - base < ncopy) {
                ncopy = dev_size - base;
            }
            if (ncopy > 0)
                memcpy(lines[slot].data, dev_mem + base, ncopy);
            if (ncopy < CD_LINE_BYTES)
                memset(lines[slot].data + ncopy, 0, CD_LINE_BYTES - ncopy);

            dirty_count++;
        }
        memcpy(lines[slot].data + off_in, in + done, chunk);
        done += chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    if (!device_ok())
        return -CD_EFAULT;

    long flushed = 0;

    /* Write every dirty line back to device memory. */
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].active)
            continue;
        unsigned long base = lines[i].line_no * CD_LINE_BYTES;
        if (base < dev_size) {
            size_t n = (size_t)CD_LINE_BYTES;
            if (dev_size - base < n)
                n = dev_size - base;
            memcpy(dev_mem + base, lines[i].data, n);
        }
        lines[i].active = 0;
        flushed++;
    }
    dirty_count = 0;

    /* A re-entrant flush (from inside a completion callback) only moves
     * data; completing requests belongs to the outer flush. */
    if (in_flush)
        return flushed;
    in_flush = 1;

    /* Complete every request that was pending when the flush started, after
     * the dirty lines reached device memory.  Snapshot and free the slots
     * before invoking, so callbacks may re-enter the layer; anything they
     * submit is completed by a later flush. */
    int        ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void      *args[CD_MAX_REQUESTS];
    int        n = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].active) {
            ids[n]  = reqs[i].id;
            fns[n]  = reqs[i].fn;
            args[n] = reqs[i].arg;
            reqs[i].active = 0;
            pending_count--;
            n++;
        }
    }

    for (int k = 0; k < n; k++)
        fns[k](ids[k], args[k]);

    in_flush = 0;
    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!device_ok())
        return -CD_EFAULT;
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    /* Registers are 32 bits wide: reject instead of letting the hardware
     * truncate. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!device_ok())
        return -CD_EFAULT;
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (fn == NULL)
        return -1;

    int slot = -1;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!reqs[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1;

    /* Pick a request id no live request is using. */
    int id = next_id;
    while (id_in_use(id)) {
        if (id == INT_MAX)
            id = 0;
        else
            id++;
    }
    if (id == INT_MAX)
        next_id = 0;
    else
        next_id = id + 1;

    reqs[slot].active = 1;
    reqs[slot].id     = id;
    reqs[slot].fn     = fn;
    reqs[slot].arg    = arg;
    pending_count++;
    return id;
}

int cd_dirty_lines(void)
{
    return dirty_count;
}

int cd_pending_requests(void)
{
    return pending_count;
}
