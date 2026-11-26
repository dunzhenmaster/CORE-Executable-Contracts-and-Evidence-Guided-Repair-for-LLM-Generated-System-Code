/*
 * cachedev.c - block cache and register layer in front of a simulated device.
 *
 * The cache keeps ONLY dirty lines (lines written by the driver and not yet
 * flushed).  A dirty line is stored whole, so a partial-line write has to fill
 * the rest of the line from device memory first, and a later flush writes the
 * whole line back.
 *
 * All bookkeeping lives in fixed tables below; there is no allocation, no
 * threading and no signals.
 */

#include "cachedev.h"

#include <string.h>

#define CD_REG_COUNT (CD_REG_BLKNO + 1)
#define CD_VALUE_MASK 0xFFFFFFFFUL

struct cd_line {
    int valid;                        /* slot currently holds a dirty line */
    unsigned long line_no;            /* which line of the device */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int used;
    cd_done_fn fn;
    void *arg;
};

static unsigned char *g_dev;          /* NULL means no device registered */
static size_t g_dev_size;

static struct cd_line g_lines[CD_MAX_LINES];
static struct cd_req g_reqs[CD_MAX_REQUESTS];
static unsigned long g_regs[CD_REG_COUNT];

/* Device size 0 on a 64-bit target is a plain unsigned long comparison. */
static int range_ok(unsigned long off, unsigned long len)
{
    if (off > (unsigned long)g_dev_size)
        return 0;
    if (len > (unsigned long)g_dev_size - off)
        return 0;
    return 1;
}

static struct cd_line *find_line(unsigned long line_no)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].line_no == line_no)
            return &g_lines[i];
    }
    return NULL;
}

static struct cd_line *alloc_line(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            return &g_lines[i];
    }
    return NULL;
}

/* Number of bytes of the given line that actually lie inside the device. */
static size_t line_bytes(unsigned long line_no)
{
    unsigned long base = line_no * (unsigned long)CD_LINE_BYTES;
    unsigned long avail;

    if (base >= (unsigned long)g_dev_size)
        return 0;
    avail = (unsigned long)g_dev_size - base;
    if (avail > (unsigned long)CD_LINE_BYTES)
        avail = (unsigned long)CD_LINE_BYTES;
    return (size_t)avail;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_dev = dev_mem;
    g_dev_size = dev_mem ? dev_size : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].line_no = 0;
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
    unsigned long total = len;

    if (!g_dev)
        return -CD_EFAULT;
    if (!dst)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;

    while (len > 0) {
        unsigned long line_no = off / (unsigned long)CD_LINE_BYTES;
        unsigned long in_line = off % (unsigned long)CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - in_line;
        struct cd_line *line;

        if (chunk > len)
            chunk = len;

        line = find_line(line_no);
        if (line)
            memcpy(out, line->data + in_line, (size_t)chunk);
        else
            memcpy(out, g_dev + off, (size_t)chunk);

        out += chunk;
        off += chunk;
        len -= chunk;
    }

    return (long)total;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long total = len;
    unsigned long first, last, line_no;
    unsigned long need = 0;
    int free_slots = 0;
    int i;

    if (!g_dev)
        return -CD_EFAULT;
    if (!src)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    first = off / (unsigned long)CD_LINE_BYTES;
    last = (off + len - 1) / (unsigned long)CD_LINE_BYTES;

    /* The cache can hold at most CD_MAX_LINES dirty lines; this write needs a
     * slot for every line it touches that is not already dirty. */
    if (last - first >= (unsigned long)CD_MAX_LINES)
        return -CD_ENOSPC;
    for (line_no = first; line_no <= last; line_no++) {
        if (!find_line(line_no))
            need++;
    }
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            free_slots++;
    }
    if (need > (unsigned long)free_slots)
        return -CD_ENOSPC;

    /* Capacity is known to be sufficient, so the update cannot fail now. */
    for (line_no = first; line_no <= last; line_no++) {
        unsigned long line_start = line_no * (unsigned long)CD_LINE_BYTES;
        unsigned long copy_start = off > line_start ? off : line_start;
        unsigned long line_end = line_start + (unsigned long)CD_LINE_BYTES;
        unsigned long copy_end = off + len;
        struct cd_line *line = find_line(line_no);

        if (!line) {
            size_t n;

            line = alloc_line();
            if (!line)
                return -CD_ENOSPC;   /* unreachable after the check above */
            line->valid = 1;
            line->line_no = line_no;
            n = line_bytes(line_no);
            if (n)
                memcpy(line->data, g_dev + line_start, n);
            if (n < CD_LINE_BYTES)
                memset(line->data + n, 0, (size_t)CD_LINE_BYTES - n);
        }

        if (copy_end > line_end)
            copy_end = line_end;
        if (copy_end > copy_start) {
            memcpy(line->data + (copy_start - line_start),
                   in + (copy_start - off),
                   (size_t)(copy_end - copy_start));
        }
    }

    return (long)total;
}

long cd_flush(void)
{
    long written = 0;
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int pending = 0;
    int i;

    if (!g_dev)
        return -CD_EFAULT;

    /* Write back every dirty line first; callbacks run only afterwards. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *line = &g_lines[i];
        unsigned long base;
        size_t n;

        if (!line->valid)
            continue;

        base = line->line_no * (unsigned long)CD_LINE_BYTES;
        n = line_bytes(line->line_no);
        if (n)
            memcpy(g_dev + base, line->data, n);

        line->valid = 0;
        line->line_no = 0;
        memset(line->data, 0, CD_LINE_BYTES);
        written++;
    }

    /* Snapshot the requests pending at flush start and retire them before any
     * callback runs, so a re-entrant submit is left for a later flush and a
     * re-entrant flush cannot complete them twice. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        g_reqs[i].used = 0;
        ids[pending] = i;
        fns[pending] = g_reqs[i].fn;
        args[pending] = g_reqs[i].arg;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
        pending++;
    }

    for (i = 0; i < pending; i++) {
        if (fns[i])
            fns[i](ids[i], args[i]);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!g_dev)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    if (value > CD_VALUE_MASK)
        return -CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!g_dev)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;

    return (long)(g_regs[reg] & CD_VALUE_MASK);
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
    int i;
    int count = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid)
            count++;
    }
    return count;
}

int cd_pending_requests(void)
{
    int i;
    int count = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            count++;
    }
    return count;
}
