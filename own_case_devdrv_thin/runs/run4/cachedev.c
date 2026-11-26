/*
 * cachedev.c - block cache and register layer in front of a simulated device.
 *
 * All bookkeeping lives in fixed static tables. No allocation, no threads,
 * no signals.
 *
 * Cache model
 * -----------
 * Each cache line holds a copy of CD_LINE_BYTES bytes of device memory plus a
 * per-byte "written by the driver, not yet flushed" mask.  device memory is
 * never touched by cd_write: only the line copy and the mask change.  A byte
 * is returned from the line copy by cd_read only when its mask bit is set;
 * every other byte is read straight out of device memory, so a DMA write by
 * the caller is observed immediately for bytes the driver has not written.
 *
 * Lines are never evicted with a write-back.  A slot that is empty, or that
 * is present but holds no unflushed bytes (its whole mask is clear, so it
 * cannot affect any read), may be reused; if a write would need more slots
 * than that, it fails with -CD_ENOSPC and the cache is left untouched.
 *
 * Flush
 * -----
 * cd_flush() writes back exactly the bytes whose mask bit is set, clears the
 * masks and returns the number of lines it wrote back.  It then completes
 * every request that was pending when the flush started, once each, in
 * submission order.  The requests are taken off the table before the first
 * callback runs, so a callback that calls back into the layer sees them gone;
 * a request submitted from a callback (or while a flush is running) is left
 * pending for a later flush.  Callbacks may re-enter cd_flush() freely.
 */

#include "cachedev.h"

#define CD_NUM_REGS 4

typedef struct {
    unsigned char data[CD_LINE_BYTES];
    unsigned char mask[CD_LINE_BYTES]; /* nonzero => driver wrote this byte, unflushed */
    unsigned long base;                /* device offset of the start of the line */
    int valid;
} cd_line_t;

typedef struct {
    cd_done_fn fn;
    void *arg;
    unsigned long seq; /* submission order */
    int active;
} cd_req_t;

static unsigned char *g_dev;
static size_t g_size;
static int g_up; /* a device is registered */

static cd_line_t g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_NUM_REGS];
static cd_req_t g_reqs[CD_MAX_REQUESTS];
static unsigned long g_seq;

static unsigned long cd_line_base(unsigned long off)
{
    return off - off % (unsigned long)CD_LINE_BYTES;
}

static int cd_find_line(unsigned long base)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid && g_lines[i].base == base)
            return i;
    return -1;
}

static int cd_line_dirty(const cd_line_t *l)
{
    int i;

    for (i = 0; i < CD_LINE_BYTES; i++)
        if (l->mask[i])
            return 1;
    return 0;
}

/* Number of slots a new line could take without writing anything back. */
static int cd_avail_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (!g_lines[i].valid || !cd_line_dirty(&g_lines[i]))
            n++;
    return n;
}

/* Take a slot for `base`: an empty one, else a present-but-clean one. */
static int cd_alloc_line(unsigned long base)
{
    int i, k, slot = -1;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (i = 0; i < CD_MAX_LINES; i++) {
            if (!cd_line_dirty(&g_lines[i])) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0)
        return -1;

    for (k = 0; k < CD_LINE_BYTES; k++) {
        g_lines[slot].mask[k] = 0;
        g_lines[slot].data[k] = 0;
    }
    g_lines[slot].base = base;
    g_lines[slot].valid = 1;
    return slot;
}

static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (!g_up)
        return 0;
    if (len > (unsigned long)g_size)
        return 0;
    if (off > (unsigned long)g_size - len)
        return 0;
    return 1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i, k;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].base = 0;
        for (k = 0; k < CD_LINE_BYTES; k++) {
            g_lines[i].data[k] = 0;
            g_lines[i].mask[k] = 0;
        }
    }
    for (i = 0; i < CD_NUM_REGS; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
        g_reqs[i].seq = 0;
        g_reqs[i].active = 0;
    }
    g_seq = 0;

    if (dev_mem == NULL) {
        g_dev = NULL;
        g_size = 0;
        g_up = 0;
    } else {
        g_dev = dev_mem;
        g_size = dev_size;
        g_up = 1;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long done = 0;

    if (!g_up)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    while (done < len) {
        unsigned long pos = off + done;
        unsigned long base = cd_line_base(pos);
        unsigned long idx = pos - base;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - idx;
        unsigned long k;
        int li;

        if (chunk > len - done)
            chunk = len - done;

        li = cd_find_line(base);
        for (k = 0; k < chunk; k++) {
            if (li >= 0 && g_lines[li].mask[idx + k])
                d[done + k] = g_lines[li].data[idx + k];
            else
                d[done + k] = g_dev[pos + k];
        }
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long start_base, end_off, end_base, base;
    unsigned long pos, remaining;
    int need = 0;

    if (!g_up)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    /* Fail before touching anything if the write does not fit. */
    start_base = cd_line_base(off);
    end_off = off + len - 1;
    end_base = cd_line_base(end_off);
    for (base = start_base;; base += CD_LINE_BYTES) {
        if (cd_find_line(base) < 0)
            need++;
        if (base == end_base)
            break;
    }
    if (need > cd_avail_lines())
        return -CD_ENOSPC;

    pos = off;
    remaining = len;
    while (remaining > 0) {
        unsigned long lbase = cd_line_base(pos);
        unsigned long idx = pos - lbase;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - idx;
        unsigned long k;
        int li;

        if (chunk > remaining)
            chunk = remaining;

        li = cd_find_line(lbase);
        if (li < 0)
            li = cd_alloc_line(lbase);
        if (li < 0)
            return -CD_ENOSPC; /* unreachable: precheck covered it */

        for (k = 0; k < chunk; k++) {
            g_lines[li].data[idx + k] = s[pos + k - off];
            g_lines[li].mask[idx + k] = 1;
        }
        pos += chunk;
        remaining -= chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    int ids[CD_MAX_REQUESTS];
    cd_req_t snap[CD_MAX_REQUESTS];
    int cnt = 0;
    int wrote = 0;
    int i, a, b;

    if (!g_up)
        return -CD_EFAULT;

    /* Write back every byte the driver has written and not yet flushed. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_line_t *l = &g_lines[i];

        if (!l->valid || !cd_line_dirty(l))
            continue;
        for (b = 0; b < CD_LINE_BYTES; b++) {
            if (l->mask[b]) {
                unsigned long o = l->base + (unsigned long)b;

                if (o < (unsigned long)g_size)
                    g_dev[o] = l->data[b];
                l->mask[b] = 0;
            }
        }
        wrote++;
    }

    /* Snapshot the requests pending right now, oldest first. */
    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (g_reqs[i].active)
            ids[cnt++] = i;
    for (a = 1; a < cnt; a++) {
        int key = ids[a];

        b = a - 1;
        while (b >= 0 && g_reqs[ids[b]].seq > g_reqs[key].seq) {
            ids[b + 1] = ids[b];
            b--;
        }
        ids[b + 1] = key;
    }

    /* Retire them before the first callback: anything submitted from here on
     * belongs to a later flush. */
    for (a = 0; a < cnt; a++) {
        snap[a] = g_reqs[ids[a]];
        g_reqs[ids[a]].fn = NULL;
        g_reqs[ids[a]].arg = NULL;
        g_reqs[ids[a]].active = 0;
    }

    for (a = 0; a < cnt; a++)
        if (snap[a].fn)
            snap[a].fn(ids[a], snap[a].arg);

    return (long)wrote;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!g_up)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;

    /* 32-bit register: the hardware discards the upper bits. */
    g_regs[reg] = value & 0xFFFFFFFFUL;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!g_up)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;

    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].active) {
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            g_reqs[i].seq = ++g_seq;
            g_reqs[i].active = 1;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid && cd_line_dirty(&g_lines[i]))
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (g_reqs[i].active)
            n++;
    return n;
}
