#include "cachedev.h"

#include <stdint.h>
#include <string.h>

/*
 * Write-back block cache with a small register file and a fixed request table.
 *
 * All state lives in file-scope statics (fixed tables): no allocation, threads,
 * signals or I/O.  The device memory itself is owned by the caller and is only
 * ever written by cd_flush().
 *
 * Cache lines are index-mapped: slot i caches device line i, so only the first
 * CD_MAX_LINES device lines are cacheable.  Each slot carries a 64-bit mask
 * naming the bytes the driver has written and not yet flushed.  A masked byte
 * is served from (and later written back from) the slot; every other byte is
 * read straight from device memory, which keeps caller DMA writes visible
 * exactly as the per-byte guarantee in cachedev.h requires.
 */

struct cd_line {
    uint64_t mask;                     /* set bit b: data[b] is authoritative  */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_request {
    unsigned char used;
    cd_done_fn fn;
    void *arg;
};

#define CD_NUM_REGS 4

static unsigned char *g_dev;
static size_t g_size;

static struct cd_line g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_NUM_REGS];
static struct cd_request g_reqs[CD_MAX_REQUESTS];

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_dev = dev_mem;
    g_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].mask = 0;
        /* data[] need not be cleared: only masked bytes are ever observed. */
    }
    for (i = 0; i < CD_NUM_REGS; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out;
    unsigned long p;

    if (g_dev == NULL)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    /* off + len must stay inside [0, g_size); this form cannot overflow. */
    if (len > g_size || off > g_size - len)
        return -CD_EFAULT;

    out = (unsigned char *)dst;

    /*
     * Per-byte resolution against the guarantee in cachedev.h: a written,
     * unflushed byte comes from its cache slot; every other byte comes from
     * device memory as it stands right now (so DMA writes are observed).
     */
    for (p = 0; p < len; p++) {
        unsigned long addr = off + p;
        unsigned long idx = addr / CD_LINE_BYTES;
        unsigned long in = addr % CD_LINE_BYTES;

        if (idx < (unsigned long)CD_MAX_LINES &&
            (g_lines[idx].mask & (1ULL << in)) != 0) {
            out[p] = g_lines[idx].data[in];
        } else {
            out[p] = g_dev[addr];
        }
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in;
    unsigned long p;

    if (g_dev == NULL)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (len > g_size || off > g_size - len)
        return -CD_EFAULT;

    /*
     * The cache covers only the first CD_MAX_LINES device lines.  Reject the
     * whole write up front - before touching any slot - if any byte lands on
     * an uncacheable line, so the cache is left unchanged (-CD_ENOSPC).
     */
    if (len != 0) {
        unsigned long first_idx = off / CD_LINE_BYTES;
        unsigned long last_idx = (off + len - 1) / CD_LINE_BYTES;

        if (first_idx >= (unsigned long)CD_MAX_LINES ||
            last_idx >= (unsigned long)CD_MAX_LINES)
            return -CD_ENOSPC;
    }

    in = (const unsigned char *)src;
    for (p = 0; p < len; p++) {
        unsigned long addr = off + p;
        unsigned long idx = addr / CD_LINE_BYTES;
        unsigned long in_line = addr % CD_LINE_BYTES;

        g_lines[idx].data[in_line] = in[p];
        g_lines[idx].mask |= (1ULL << in_line);
    }
    return (long)len;
}

long cd_flush(void)
{
    int slots[CD_MAX_REQUESTS];
    int pending_at_start;
    int i, k;
    long written;

    if (g_dev == NULL)
        return -CD_EFAULT;

    /*
     * Snapshot the exact pending slots before any callback runs.  A callback
     * may submit more requests (even reusing a slot freed below); those are
     * absent from this snapshot and so are completed by a later flush.
     */
    pending_at_start = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            slots[pending_at_start++] = i;
    }

    /* Complete each request pending at flush start, once, in submission order
     * (slots were captured from low to high index). */
    for (k = 0; k < pending_at_start; k++) {
        int slot = slots[k];
        struct cd_request r;

        r = g_reqs[slot];           /* snapshot: the callback may reuse state  */
        g_reqs[slot].used = 0;
        g_reqs[slot].fn = NULL;
        g_reqs[slot].arg = NULL;
        r.fn(slot, r.arg);
    }

    /*
     * Write back exactly the driver-written bytes of every dirty line, then
     * drop their masks.  Bytes the driver never wrote are not touched, so a
     * concurrent DMA change to a sibling byte survives the flush.
     */
    written = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        uint64_t mask = g_lines[i].mask;
        unsigned long line_off;

        if (mask == 0)
            continue;

        line_off = (unsigned long)i * CD_LINE_BYTES;
        while (mask != 0) {
            unsigned b = (unsigned)__builtin_ctzll(mask);
            uint64_t bit = 1ULL << b;

            g_dev[line_off + b] = g_lines[i].data[b];
            mask &= ~bit;
        }
        g_lines[i].mask = 0;
        written++;
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (g_dev == NULL)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;

    /* Registers are architecturally 32 bits wide: the upper bits are dropped. */
    g_regs[reg] = (unsigned long)(uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (g_dev == NULL)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;

    return (long)(uint32_t)g_regs[reg];
}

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
    int n = 0;
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].mask != 0)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            n++;
    }
    return n;
}
