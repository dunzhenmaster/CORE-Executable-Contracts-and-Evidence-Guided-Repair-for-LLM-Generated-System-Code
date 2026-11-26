/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * See cachedev.h for the model. In short:
 *   - the cache holds ONLY dirty lines (lines the driver has written but not
 *     flushed). A dirty line is stored as a whole 64-byte image, snapshotted
 *     from device memory when the line is first dirtied and then patched by
 *     every cd_write that touches it, so a partial write never disturbs the
 *     rest of the line and cd_read can serve a dirty line entirely from the
 *     cache. Lines that are not dirty are read straight from device memory.
 *   - device registers are 32 bits wide; a write that does not fit is rejected
 *     rather than silently truncated.
 *   - requests are completion callbacks completed by cd_flush() after the
 *     dirty lines have been written back. Callbacks may re-enter the layer.
 *
 * All state lives in fixed static tables; no allocation, no threads, no
 * signals.
 */

#include "cachedev.h"
#include <string.h>

#define CD_REG_COUNT 4

/* ------------------------------------------------------------------ state */

static unsigned char *g_mem;   /* device memory, NULL when unregistered */
static size_t         g_size;  /* device size in bytes */

static unsigned long  g_regs[CD_REG_COUNT];

typedef struct {
    int           valid;  /* slot currently holds this dirty line */
    unsigned long index;  /* line index: byte offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

static cd_line g_lines[CD_MAX_LINES];

typedef struct {
    int         used;
    cd_done_fn  fn;
    void       *arg;
} cd_req;

static cd_req g_reqs[CD_MAX_REQUESTS];

/* --------------------------------------------------------------- helpers */

static int cd_registered(void)
{
    return g_mem != NULL && g_size > 0;
}

static unsigned long cd_line_off(unsigned long index)
{
    return index * (unsigned long)CD_LINE_BYTES;
}

/* Number of bytes the line actually has inside the device (the last line may
 * be shorter than CD_LINE_BYTES). */
static unsigned long cd_line_len(unsigned long index)
{
    unsigned long start = cd_line_off(index);
    unsigned long rest;

    if (start >= (unsigned long)g_size)
        return 0;
    rest = (unsigned long)g_size - start;
    return rest < (unsigned long)CD_LINE_BYTES ? rest : (unsigned long)CD_LINE_BYTES;
}

/* Existing dirty line for this index, or NULL. */
static cd_line *cd_find_line(unsigned long index)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].index == index)
            return &g_lines[i];
    }
    return NULL;
}

/* Free slot, or NULL when the line table is full. */
static cd_line *cd_free_line(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            return &g_lines[i];
    }
    return NULL;
}

/* Create a dirty line by snapshotting the device's current content, so that
 * bytes the driver does not write keep their device value. Returns NULL when
 * no slot is available. */
static cd_line *cd_new_line(unsigned long index)
{
    cd_line *ln = cd_free_line();

    if (ln == NULL)
        return NULL;
    ln->valid = 1;
    ln->index = index;
    memset(ln->data, 0, CD_LINE_BYTES);
    memcpy(ln->data, g_mem + cd_line_off(index), cd_line_len(index));
    return ln;
}

/* ------------------------------------------------------------ cache path */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem = dev_mem;
    g_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].index = 0;
        memset(g_lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
    for (i = 0; i < CD_REG_COUNT; i++)
        g_regs[i] = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned long pos;

    if (!cd_registered())
        return -(long)CD_EFAULT;
    if (len > 0 && dst == NULL)
        return -(long)CD_EINVAL;
    if (off > (unsigned long)g_size || len > (unsigned long)g_size - off)
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    pos = off;
    while (pos < off + len) {
        unsigned long index = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = cd_line_off(index);
        unsigned long llen = cd_line_len(index);
        unsigned long inoff = pos - lstart;
        unsigned long want = off + len - pos;
        unsigned long n;
        unsigned char *sink = out + (pos - off);
        cd_line *ln;

        if (inoff >= llen) /* defensive: cannot happen for a valid range */
            break;
        n = llen - inoff;
        if (n > want)
            n = want;

        ln = cd_find_line(index);
        if (ln != NULL)
            memcpy(sink, ln->data + inoff, n); /* whole line served from cache */
        else
            memcpy(sink, g_mem + pos, n);      /* clean line: straight from device */
        pos += n;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long pos, end, index, first, last, newlines;
    int free_slots, i;

    if (!cd_registered())
        return -(long)CD_EFAULT;
    if (len > 0 && src == NULL)
        return -(long)CD_EINVAL;
    if (off > (unsigned long)g_size || len > (unsigned long)g_size - off)
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    end = off + len;

    /* Capacity check first: a write that cannot be cached must leave the cache
     * completely unchanged, so decide before touching anything. */
    first = off / (unsigned long)CD_LINE_BYTES;
    last = (end - 1) / (unsigned long)CD_LINE_BYTES;
    free_slots = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            free_slots++;
    }
    newlines = 0;
    for (index = first; index <= last; index++) {
        if (cd_find_line(index) == NULL)
            newlines++;
    }
    if (newlines > (unsigned long)free_slots)
        return -(long)CD_ENOSPC;

    pos = off;
    while (pos < end) {
        unsigned long lstart, llen, inoff, n;
        cd_line *ln;

        index = pos / (unsigned long)CD_LINE_BYTES;
        lstart = cd_line_off(index);
        llen = cd_line_len(index);
        inoff = pos - lstart;

        ln = cd_find_line(index);
        if (ln == NULL)
            ln = cd_new_line(index); /* capacity already guaranteed above */
        if (ln == NULL)
            return -(long)CD_ENOSPC;

        if (inoff >= llen)
            break;
        n = llen - inoff;
        if (n > end - pos)
            n = end - pos;
        memcpy(ln->data + inoff, in + (pos - off), n);
        pos += n;
    }
    return (long)len;
}

long cd_flush(void)
{
    /* Requests that were pending when this flush started. They are detached
     * from the table up front (with their callbacks copied aside) so that a
     * re-entrant cd_flush(), or a cd_submit() from inside a callback, can
     * neither complete them twice nor lose a newly submitted request. */
    cd_done_fn snap_fn[CD_MAX_REQUESTS];
    void      *snap_arg[CD_MAX_REQUESTS];
    int        snap_id[CD_MAX_REQUESTS];
    int        snap_n = 0;
    int        written = 0;
    int        i;

    if (!cd_registered())
        return -(long)CD_EFAULT;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            snap_fn[snap_n] = g_reqs[i].fn;
            snap_arg[snap_n] = g_reqs[i].arg;
            snap_id[snap_n] = i;
            snap_n++;
            g_reqs[i].used = 0;
            g_reqs[i].fn = NULL;
            g_reqs[i].arg = NULL;
        }
    }

    /* Write back only the lines that are dirty now: lines dirtied from inside
     * a callback below are not part of this flush. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid) {
            unsigned long lstart = cd_line_off(g_lines[i].index);
            unsigned long llen = cd_line_len(g_lines[i].index);

            memcpy(g_mem + lstart, g_lines[i].data, llen);
            g_lines[i].valid = 0;
            g_lines[i].index = 0;
            memset(g_lines[i].data, 0, CD_LINE_BYTES);
            written++;
        }
    }

    /* Complete, only after the dirty data has reached device memory. */
    for (i = 0; i < snap_n; i++) {
        cd_done_fn fn = snap_fn[i];

        if (fn != NULL)
            fn(snap_id[i], snap_arg[i]);
    }

    return (long)written;
}

/* -------------------------------------------------------------- registers */

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_registered())
        return -(long)CD_EFAULT;
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -(long)CD_EINVAL;
    /* Registers are 32 bits wide; the hardware would silently truncate, so a
     * value that does not fit is rejected here instead. */
    if (value > 0xFFFFFFFFUL)
        return -(long)CD_EINVAL;

    g_regs[reg] = value & 0xFFFFFFFFUL;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_registered())
        return -(long)CD_EFAULT;
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -(long)CD_EINVAL;

    return (long)g_regs[reg];
}

/* --------------------------------------------------------------- requests */

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;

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
