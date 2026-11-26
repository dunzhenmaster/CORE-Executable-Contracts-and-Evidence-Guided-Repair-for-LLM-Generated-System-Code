/* Block cache and register layer in front of a simulated device.
 *
 * The cache holds only dirty (write-back) lines, keyed by line index, in a
 * fixed table. Device memory is owned by the caller and may change at any
 * time (DMA): a dirty line is returned whole from the cached copy, a clean
 * line is read straight from device memory.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NREGS 4
#define CD_REG_MAX_VALUE 0xffffffffUL

typedef struct {
    int used;
    unsigned long line;                /* line index = byte offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    int used;
    int id;
    cd_done_fn fn;
    void *arg;
} cd_req_t;

static unsigned char *g_mem;
static size_t g_size;
static cd_line_t g_lines[CD_MAX_LINES];
static cd_req_t g_reqs[CD_MAX_REQUESTS];
static unsigned int g_regs[CD_NREGS];
static int g_nlines;
static int g_nreqs;
static int g_next_id;

/* ---------- helpers ---------------------------------------------------- */

static int range_ok(unsigned long off, unsigned long len)
{
    unsigned long size = (unsigned long)g_size;

    if (g_mem == NULL)
        return 0;
    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

/* Number of device bytes that actually exist in the given line. */
static size_t line_bytes(unsigned long line)
{
    unsigned long start = line * (unsigned long)CD_LINE_BYTES;
    size_t avail;

    if (start >= (unsigned long)g_size)
        return 0;
    avail = g_size - (size_t)start;
    if (avail > CD_LINE_BYTES)
        avail = CD_LINE_BYTES;
    return avail;
}

static int line_lookup(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].line == line)
            return i;
    }
    return -1;
}

/* Take a snapshot of the device line and mark it dirty. */
static int line_alloc(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used) {
            size_t n = line_bytes(line);

            memset(g_lines[i].data, 0, CD_LINE_BYTES);
            if (n > 0)
                memcpy(g_lines[i].data, g_mem + line * (unsigned long)CD_LINE_BYTES, n);
            g_lines[i].line = line;
            g_lines[i].used = 1;
            g_nlines++;
            return i;
        }
    }
    return -1;
}

/* ---------- device registration ---------------------------------------- */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    g_mem = dev_mem;
    g_size = (dev_mem != NULL) ? dev_size : 0;
    memset(g_lines, 0, sizeof g_lines);
    memset(g_reqs, 0, sizeof g_reqs);
    memset(g_regs, 0, sizeof g_regs);
    g_nlines = 0;
    g_nreqs = 0;
    g_next_id = 0;
}

/* ---------- cache path ------------------------------------------------- */

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned long pos;
    unsigned long end;

    if (dst == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    pos = off;
    end = off + len;
    while (pos < end) {
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = line * (unsigned long)CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - (pos - lstart);
        int slot;

        if (chunk > end - pos)
            chunk = end - pos;
        slot = line_lookup(line);
        if (slot >= 0)
            memcpy(out, g_lines[slot].data + (size_t)(pos - lstart), (size_t)chunk);
        else
            memcpy(out, g_mem + pos, (size_t)chunk);
        pos += chunk;
        out += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first;
    unsigned long last;
    unsigned long needed = 0;
    unsigned long pos;
    unsigned long end;
    unsigned long l;

    if (src == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    first = off / (unsigned long)CD_LINE_BYTES;
    last = (off + len - 1) / (unsigned long)CD_LINE_BYTES;

    /* Validate first: an ENOSPC failure must leave the cache untouched. */
    for (l = first;; l++) {
        if (line_lookup(l) < 0)
            needed++;
        if (l == last)
            break;
    }
    if (needed > (unsigned long)(CD_MAX_LINES - g_nlines))
        return -CD_ENOSPC;

    pos = off;
    end = off + len;
    while (pos < end) {
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long lstart = line * (unsigned long)CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - (pos - lstart);
        int slot;

        if (chunk > end - pos)
            chunk = end - pos;
        slot = line_lookup(line);
        if (slot < 0) {
            slot = line_alloc(line);
            if (slot < 0)
                return -CD_ENOSPC; /* cannot happen after the check above */
        }
        memcpy(g_lines[slot].data + (size_t)(pos - lstart), in, (size_t)chunk);
        pos += chunk;
        in += chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    int pending = 0;
    int i;
    long written = 0;

    if (g_mem == NULL)
        return -CD_EFAULT;

    /* Write back every dirty line first. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].used)
            continue;
        {
            size_t n = line_bytes(g_lines[i].line);

            if (n > 0)
                memcpy(g_mem + g_lines[i].line * (unsigned long)CD_LINE_BYTES,
                       g_lines[i].data, n);
        }
        g_lines[i].used = 0;
        written++;
    }
    g_nlines = 0;

    /* Snapshot the requests pending at the start of this flush; re-entrant
     * submissions from callbacks land in now-free slots and stay pending. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            fns[pending] = g_reqs[i].fn;
            args[pending] = g_reqs[i].arg;
            ids[pending] = g_reqs[i].id;
            pending++;
            g_reqs[i].used = 0;
            g_nreqs--;
        }
    }

    for (i = 0; i < pending; i++) {
        if (fns[i] != NULL)
            fns[i](ids[i], args[i]);
    }

    return written;
}

/* ---------- device registers ------------------------------------------- */

static int reg_ok(int reg)
{
    return reg >= 0 && reg < CD_NREGS;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (g_mem == NULL)
        return -CD_EFAULT;
    if (!reg_ok(reg))
        return -CD_EINVAL;
    if (value > CD_REG_MAX_VALUE)
        return -CD_EINVAL;
    g_regs[reg] = (unsigned int)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (g_mem == NULL)
        return -CD_EFAULT;
    if (!reg_ok(reg))
        return -CD_EINVAL;
    return (long)(unsigned long)g_regs[reg];
}

/* ---------- requests --------------------------------------------------- */

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            int id = g_next_id;

            g_reqs[i].used = 1;
            g_reqs[i].id = id;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            g_nreqs++;
            g_next_id = (g_next_id + 1) & 0x3fffffff;
            return id;
        }
    }
    return -1;
}

/* ---------- queries ---------------------------------------------------- */

int cd_dirty_lines(void)
{
    return g_nlines;
}

int cd_pending_requests(void)
{
    return g_nreqs;
}
