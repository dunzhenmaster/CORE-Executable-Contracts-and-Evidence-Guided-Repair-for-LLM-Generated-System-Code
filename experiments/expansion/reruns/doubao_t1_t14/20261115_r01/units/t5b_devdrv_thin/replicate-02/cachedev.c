#include "cachedev.h"

#include <stdint.h>

/*
 * Block cache + 32-bit register layer in front of a caller-owned device
 * memory region. All state lives in file-scope fixed-size tables; there is
 * no allocator, no threads and no I/O in this file.
 *
 * Because the caller may change device memory at any time (a simulated DMA
 * write), a cache line only ever holds bytes the driver itself wrote. Each
 * line carries a 64-bit dirty-byte mask: cd_read serves masked bytes from the
 * line and every other byte directly from live device memory, so DMA updates
 * are never hidden. cd_flush copies only the masked bytes back, leaving the
 * rest of device memory untouched.
 */

#define CD_NREGS 4u

struct cd_line {
    int valid;                 /* slot in use (it is dirty while in use) */
    unsigned long tag;         /* device line index: byte offset / CD_LINE_BYTES */
    unsigned long long mask;   /* bit j set => data[j] holds a driver write */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int used;
    int id;                    /* request id handed back to the callback */
    cd_done_fn fn;
    void *arg;
};

static unsigned char *g_mem;
static size_t g_size;

static struct cd_line g_lines[CD_MAX_LINES];

static uint32_t g_regs[CD_NREGS];

/* Pending requests live in a ring of CD_MAX_REQUESTS entries. */
static struct cd_req g_reqs[CD_MAX_REQUESTS];
static int g_head;            /* oldest pending entry */
static int g_count;           /* number of pending entries */
static int g_next_id;         /* monotonic request id source */

static int cd_find_line(unsigned long tag)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].tag == tag)
            return i;
    }
    return -1;
}

static int cd_alloc_line(unsigned long tag)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid) {
            g_lines[i].valid = 1;
            g_lines[i].tag = tag;
            g_lines[i].mask = 0;
            return i;
        }
    }
    return -1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    g_mem = dev_mem;
    g_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].tag = 0;
        g_lines[i].mask = 0;
    }

    for (i = 0; i < (int)CD_NREGS; i++)
        g_regs[i] = 0;

    g_head = 0;
    g_count = 0;
    g_next_id = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].id = 0;
        g_reqs[i].fn = 0;
        g_reqs[i].arg = 0;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = dst;
    unsigned long i;

    if (g_mem == 0)
        return -(long)CD_EFAULT;
    if (dst == 0)
        return -(long)CD_EINVAL;
    if (off > g_size || len > g_size - off)
        return -(long)CD_EFAULT;

    for (i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long tag = addr / CD_LINE_BYTES;
        unsigned int in_line = (unsigned int)(addr % CD_LINE_BYTES);
        int slot = cd_find_line(tag);

        if (slot >= 0 && (g_lines[slot].mask & (1ULL << in_line)))
            out[i] = g_lines[slot].data[in_line];
        else
            out[i] = g_mem[addr];
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = src;
    unsigned long first_tag, last_tag, tag;
    long needed;
    int free_slots, slot, i;
    unsigned long k;

    if (g_mem == 0)
        return -(long)CD_EFAULT;
    if (src == 0)
        return -(long)CD_EINVAL;
    if (off > g_size || len > g_size - off)
        return -(long)CD_EFAULT;

    if (len == 0)
        return 0;

    /*
     * Pre-flight: count distinct line tags this write needs that are not
     * resident yet, and reject the whole write before touching anything if
     * the fixed table cannot hold them (cache must stay unchanged).
     */
    first_tag = off / CD_LINE_BYTES;
    last_tag = (off + len - 1) / CD_LINE_BYTES;

    needed = 0;
    for (tag = first_tag; tag <= last_tag; tag++) {
        if (cd_find_line(tag) < 0)
            needed++;
    }

    free_slots = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            free_slots++;
    }
    if (needed > free_slots)
        return -(long)CD_ENOSPC;

    for (k = 0; k < len; k++) {
        unsigned long addr = off + k;
        unsigned long line_tag = addr / CD_LINE_BYTES;
        unsigned int in_line = (unsigned int)(addr % CD_LINE_BYTES);

        slot = cd_find_line(line_tag);
        if (slot < 0) {
            slot = cd_alloc_line(line_tag);
            /* The pre-flight check guarantees this succeeds. */
            if (slot < 0)
                return -(long)CD_ENOSPC;
        }

        g_lines[slot].data[in_line] = in[k];
        g_lines[slot].mask |= (1ULL << in_line);
    }

    return (long)len;
}

long cd_flush(void)
{
    struct cd_snapshot {
        int id;
        cd_done_fn fn;
        void *arg;
    } snap[CD_MAX_REQUESTS];
    long written_lines;
    int n, k, slot;

    if (g_mem == 0)
        return -(long)CD_EFAULT;

    /* Write back every dirty byte; device memory changes only here. */
    written_lines = 0;
    for (slot = 0; slot < CD_MAX_LINES; slot++) {
        unsigned int j;

        if (!g_lines[slot].valid)
            continue;

        for (j = 0; j < CD_LINE_BYTES; j++) {
            if (g_lines[slot].mask & (1ULL << j))
                g_mem[g_lines[slot].tag * CD_LINE_BYTES + j] =
                    g_lines[slot].data[j];
        }

        g_lines[slot].valid = 0;
        g_lines[slot].tag = 0;
        g_lines[slot].mask = 0;
        written_lines++;
    }

    /*
     * Snapshot the requests pending when the flush started, then release
     * their ring slots before invoking any callback. A request submitted by
     * a callback therefore lands in a free slot and stays pending for a
     * later flush. Callbacks fire in submission (ring) order, once each.
     */
    n = g_count;
    for (k = 0; k < n; k++) {
        int idx = (g_head + k) % CD_MAX_REQUESTS;

        snap[k].id = g_reqs[idx].id;
        snap[k].fn = g_reqs[idx].fn;
        snap[k].arg = g_reqs[idx].arg;
        g_reqs[idx].used = 0;
        g_reqs[idx].fn = 0;
        g_reqs[idx].arg = 0;
    }
    g_head = (g_head + n) % CD_MAX_REQUESTS;
    g_count -= n;

    for (k = 0; k < n; k++)
        snap[k].fn(snap[k].id, snap[k].arg);

    return written_lines;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || (unsigned int)reg >= CD_NREGS)
        return -(long)CD_EINVAL;

    /* The register is 32 bits wide: the hardware keeps the low 32 bits. */
    g_regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || (unsigned int)reg >= CD_NREGS)
        return -(long)CD_EINVAL;

    return (long)(unsigned long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int idx;

    if (fn == 0 || g_count >= CD_MAX_REQUESTS)
        return -1;

    idx = (g_head + g_count) % CD_MAX_REQUESTS;
    g_reqs[idx].used = 1;
    g_reqs[idx].id = g_next_id++;
    g_reqs[idx].fn = fn;
    g_reqs[idx].arg = arg;
    g_count++;

    return g_reqs[idx].id;
}

int cd_dirty_lines(void)
{
    int n = 0, i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].mask != 0)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    return g_count;
}
