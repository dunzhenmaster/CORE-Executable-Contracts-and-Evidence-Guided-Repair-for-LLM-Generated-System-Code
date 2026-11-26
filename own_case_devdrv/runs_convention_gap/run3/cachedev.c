/*
 * Block cache and register layer in front of a simulated device.
 *
 * The cache is a small fully-associative table of CD_MAX_LINES lines. A line
 * slot is either free (line == -1) or holds the *tag* (device line number) of a
 * line the driver has dirtied. Only dirty lines are cached: cd_read returns the
 * cached byte when the byte's line is dirty and the device's own byte otherwise,
 * and cd_write never touches device memory -- it only fills/creates cached
 * lines, so device memory changes only inside cd_flush().
 *
 * All bookkeeping lives in statics; no allocator, no threads, no signals.
 */

#include "cachedev.h"

#include <string.h>

#define CD_REG_COUNT 4
#define CD_REG_MASK  0xFFFFFFFFUL

typedef struct {
    int line;                        /* device line index, or -1 when free */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_req_t;

static unsigned char *g_mem;         /* device memory owned by the caller */
static unsigned long  g_size;        /* its size in bytes */

static cd_line_t      g_lines[CD_MAX_LINES];
static unsigned long  g_regs[CD_REG_COUNT];
static cd_req_t       g_reqs[CD_MAX_REQUESTS];

/* Number of bytes the device line `line` really has: a device whose size is not
 * a multiple of CD_LINE_BYTES has a short final line. Callers only ever look up
 * lines that a range-checked request reached, so line*CD_LINE_BYTES <= g_size. */
static unsigned long cd_line_span(unsigned long line)
{
    unsigned long base = line * (unsigned long)CD_LINE_BYTES;
    unsigned long rest = g_size - base;

    return rest < (unsigned long)CD_LINE_BYTES ? rest : (unsigned long)CD_LINE_BYTES;
}

/* Index of the slot holding `line`, or -1. */
static int cd_find(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].line == (int)line)
            return i;
    return -1;
}

/* Index of a free slot, or -1 when the cache is full. */
static int cd_alloc(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].line < 0)
            return i;
    return -1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem = dev_mem;
    g_size = (unsigned long)dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].line = -1;
        memset(g_lines[i].data, 0, sizeof g_lines[i].data);
    }
    for (i = 0; i < CD_REG_COUNT; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long done = 0;

    if (len == 0)
        return 0;
    if (!g_mem)
        return -CD_EFAULT;
    if (off > g_size || len > g_size - off)
        return -CD_EFAULT;
    if (!dst)
        return -CD_EINVAL;

    while (done < len) {
        unsigned long cur = off + done;
        unsigned long line = cur / (unsigned long)CD_LINE_BYTES;
        unsigned long in_line = cur % (unsigned long)CD_LINE_BYTES;
        unsigned long span = cd_line_span(line);
        unsigned long n = span - in_line;
        int slot;

        if (n > len - done)
            n = len - done;

        slot = cd_find(line);
        if (slot >= 0)
            memcpy(d + done, g_lines[slot].data + in_line, n);
        else
            memcpy(d + done, g_mem + cur, n);

        done += n;
    }
    return (long)done;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first, last, line, done = 0;
    int fresh[CD_MAX_LINES];
    int nfresh = 0;

    if (len == 0)
        return 0;
    if (!g_mem)
        return -CD_EFAULT;
    if (off > g_size || len > g_size - off)
        return -CD_EFAULT;
    if (!src)
        return -CD_EINVAL;

    first = off / (unsigned long)CD_LINE_BYTES;
    last = (off + len - 1) / (unsigned long)CD_LINE_BYTES;

    /*
     * First pass: make sure every touched line has a slot. A new slot is filled
     * with the device's current bytes, so a later partial write keeps the
     * untouched bytes of the line intact. Nothing is modified yet, so on failure
     * the slots created here can simply be released and the cache is unchanged.
     */
    for (line = first; line <= last; line++) {
        int slot = cd_find(line);

        if (slot >= 0)
            continue;
        slot = cd_alloc();
        if (slot < 0) {
            while (nfresh > 0)
                g_lines[fresh[--nfresh]].line = -1;
            return -CD_ENOSPC;
        }
        g_lines[slot].line = (int)line;
        memcpy(g_lines[slot].data, g_mem + line * (unsigned long)CD_LINE_BYTES,
               cd_line_span(line));
        fresh[nfresh++] = slot;
    }

    /* Second pass: the data now lives in the cache only; the device is untouched. */
    while (done < len) {
        unsigned long cur = off + done;
        unsigned long line_no = cur / (unsigned long)CD_LINE_BYTES;
        unsigned long in_line = cur % (unsigned long)CD_LINE_BYTES;
        unsigned long span = cd_line_span(line_no);
        unsigned long n = span - in_line;
        int slot;

        if (n > len - done)
            n = len - done;

        slot = cd_find(line_no);
        if (slot < 0)
            return -CD_EFAULT;             /* unreachable: allocated above */
        memcpy(g_lines[slot].data + in_line, s + done, n);

        done += n;
    }
    return (long)done;
}

long cd_flush(void)
{
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    int nreq = 0;
    unsigned long bytes = 0;
    int i;

    if (!g_mem)
        return -CD_EFAULT;

    /*
     * Take the set of requests that are pending *now* and remove it from the
     * table before anything else. A callback may submit new requests (and may
     * even call cd_flush() again); those belong to a later flush, and detaching
     * this set first keeps a re-entrant flush from completing the same request
     * twice.
     */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            g_reqs[i].used = 0;
            ids[nreq] = i;
            fns[nreq] = g_reqs[i].fn;
            args[nreq] = g_reqs[i].arg;
            nreq++;
        }
    }

    /* Push every dirty line to the device and invalidate the cache. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].line >= 0) {
            unsigned long line = (unsigned long)g_lines[i].line;
            unsigned long span = cd_line_span(line);

            memcpy(g_mem + line * (unsigned long)CD_LINE_BYTES, g_lines[i].data, span);
            bytes += span;
            g_lines[i].line = -1;
        }
    }

    /* The data has reached the device, so the requests may complete. */
    for (i = 0; i < nreq; i++) {
        if (fns[i])
            fns[i](ids[i], args[i]);
    }

    return (long)bytes;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    if (value > CD_REG_MASK)                 /* the register is 32 bits wide */
        return -CD_EINVAL;

    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;

    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (!fn)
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

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].line >= 0)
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
