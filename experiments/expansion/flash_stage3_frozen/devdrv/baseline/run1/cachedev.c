/* cachedev.c - write-back block cache and 32-bit register layer.
 *
 * Self-contained: all bookkeeping lives in fixed-size static tables owned by
 * this module. No allocation, no threads, no signals, no file system access.
 */

#include "cachedev.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Static state                                                        */
/* ------------------------------------------------------------------ */

struct cd_line {
    int           used;                     /* 1 when this line is dirty */
    unsigned long base;                     /* line-aligned device offset  */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int         used;
    int         id;
    cd_done_fn  fn;
    void       *arg;
};

static unsigned char *g_mem;                /* device memory, NULL if none */
static size_t         g_size;

static struct cd_line g_lines[CD_MAX_LINES];
static unsigned long  g_regs[4];
static struct cd_req  g_reqs[CD_MAX_REQUESTS];

static unsigned long  g_next_id;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static int device_ok(void)
{
    return g_mem != NULL;
}

/* Validate [off, off+len) against the device region. len == 0 is accepted
 * only when off itself lies on the region boundary. */
static int range_ok(unsigned long off, unsigned long len)
{
    if (len > (unsigned long)g_size)
        return 0;
    if (off > (unsigned long)g_size - len)
        return 0;
    return 1;
}

static struct cd_line *line_find(unsigned long base)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].base == base)
            return &g_lines[i];
    }
    return NULL;
}

static struct cd_line *line_alloc(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used)
            return &g_lines[i];
    }
    return NULL;
}

/* Snapshot the device's bytes for a line so that a partial write keeps the
 * untouched bytes of that line stable. Bytes outside the device are zeroed
 * and never written back. */
static void line_snapshot(struct cd_line *ln, unsigned long base)
{
    unsigned long i;

    ln->used = 1;
    ln->base = base;
    for (i = 0; i < CD_LINE_BYTES; i++) {
        unsigned long a = base + i;

        ln->data[i] = (a < (unsigned long)g_size) ? g_mem[a] : (unsigned char)0;
    }
}

static unsigned long line_writeback_len(const struct cd_line *ln)
{
    unsigned long n = (unsigned long)g_size - ln->base;

    if (n > CD_LINE_BYTES)
        n = CD_LINE_BYTES;
    return n;
}

/* ------------------------------------------------------------------ */
/* Initialisation                                                      */
/* ------------------------------------------------------------------ */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem = dev_mem;
    g_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].used = 0;
        g_lines[i].base = 0;
        memset(g_lines[i].data, 0, sizeof g_lines[i].data);
    }
    for (i = 0; i < 4; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].id = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
    g_next_id = 0;
}

/* ------------------------------------------------------------------ */
/* Cache path                                                          */
/* ------------------------------------------------------------------ */

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned long pos;

    if (!device_ok())
        return -(long)CD_EFAULT;
    if (dst == NULL)
        return -(long)CD_EINVAL;
    if (!range_ok(off, len))
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    pos = 0;
    while (pos < len) {
        unsigned long a = off + pos;
        unsigned long base = a & ~((unsigned long)CD_LINE_BYTES - 1);
        unsigned long idx = a - base;
        unsigned long chunk = CD_LINE_BYTES - idx;
        struct cd_line *ln = line_find(base);

        if (chunk > len - pos)
            chunk = len - pos;

        if (ln != NULL) {
            memcpy(out + pos, ln->data + idx, chunk);
        } else {
            memcpy(out + pos, g_mem + a, chunk);
        }
        pos += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first, last, base;
    unsigned long need = 0;
    unsigned long avail = 0;
    unsigned long pos;
    int i;

    if (!device_ok())
        return -(long)CD_EFAULT;
    if (src == NULL)
        return -(long)CD_EINVAL;
    if (!range_ok(off, len))
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;

    first = (off & ~((unsigned long)CD_LINE_BYTES - 1));
    last  = ((off + len - 1) & ~((unsigned long)CD_LINE_BYTES - 1));

    /* Count freely available lines and how many distinct new lines the
     * write needs. Reject before touching the cache so a failed write
     * leaves it unchanged. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used)
            avail++;
    }
    for (base = first; base <= last; base += CD_LINE_BYTES) {
        if (line_find(base) == NULL) {
            need++;
            if (need > avail)
                return -(long)CD_ENOSPC;
        }
    }

    pos = 0;
    while (pos < len) {
        unsigned long a = off + pos;
        unsigned long lb = a & ~((unsigned long)CD_LINE_BYTES - 1);
        unsigned long idx = a - lb;
        unsigned long chunk = CD_LINE_BYTES - idx;
        struct cd_line *ln = line_find(lb);

        if (chunk > len - pos)
            chunk = len - pos;

        if (ln == NULL) {
            ln = line_alloc();
            if (ln == NULL)
                return -(long)CD_ENOSPC; /* cannot happen: checked above */
            line_snapshot(ln, lb);
        }
        memcpy(ln->data + idx, in + pos, chunk);
        pos += chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    struct cd_req done[CD_MAX_REQUESTS];
    int ndone = 0;
    long n = 0;
    int i;

    if (!device_ok())
        return -(long)CD_EFAULT;

    /* Snapshot the requests pending at the start of this flush. They are
     * detached from the table before any callback runs, so a request
     * submitted from a callback stays pending for a later flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            done[ndone] = g_reqs[i];
            ndone++;
            g_reqs[i].used = 0;
            g_reqs[i].fn = NULL;
            g_reqs[i].arg = NULL;
        }
    }

    /* Write every dirty line back to device memory, then invalidate it. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *ln = &g_lines[i];

        if (!ln->used)
            continue;
        memcpy(g_mem + ln->base, ln->data, line_writeback_len(ln));
        ln->used = 0;
        n++;
    }

    /* Complete the detached requests after the data has landed. */
    for (i = 0; i < ndone; i++) {
        if (done[i].fn != NULL)
            done[i].fn(done[i].id, done[i].arg);
    }

    return n;
}

/* ------------------------------------------------------------------ */
/* Device registers                                                    */
/* ------------------------------------------------------------------ */

long cd_reg_write(int reg, unsigned long value)
{
    if (!device_ok())
        return -(long)CD_EFAULT;
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -(long)CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -(long)CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!device_ok())
        return -(long)CD_EFAULT;
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -(long)CD_EINVAL;

    return (long)g_regs[reg];
}

/* ------------------------------------------------------------------ */
/* Requests                                                            */
/* ------------------------------------------------------------------ */

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            int id = (int)(g_next_id % 0x7FFFFFFFUL);

            g_next_id = (g_next_id + 1) % 0x7FFFFFFFUL;
            g_reqs[i].used = 1;
            g_reqs[i].id = id;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            return id;
        }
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
