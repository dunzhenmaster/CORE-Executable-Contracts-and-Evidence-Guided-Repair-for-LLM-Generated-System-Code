/*
 * cachedev.c - write-back block cache, 32-bit device registers and a small
 * fixed-size request/completion table in front of a simulated device.
 *
 * The cache holds dirty lines only: a line enters the cache when the driver
 * first writes it (read-for-ownership fills the untouched bytes from the
 * device at that moment) and leaves it when cd_flush() writes it back.
 * cd_read() never populates the cache, so DMA writes by the device are
 * visible for every line that is not dirty.
 */

#include <string.h>

#include "cachedev.h"

#define CD_NUM_REGS 4
#define CD_NO_LINE  (~(unsigned long)0)

#define CD_REQ_FREE      0
#define CD_REQ_PENDING   1
#define CD_REQ_DONE      2

typedef struct cd_request {
    cd_done_fn    fn;
    void         *arg;
    unsigned long seq;      /* submission order */
    unsigned char state;
} cd_request;

/* Registered device and device registers. */
static unsigned char *g_dev_mem;
static size_t         g_dev_size;
static unsigned long  g_regs[CD_NUM_REGS];

/* Dirty-line cache. */
static unsigned char g_line_data[CD_MAX_LINES][CD_LINE_BYTES];
static unsigned long g_line_no[CD_MAX_LINES];
static unsigned char g_line_used[CD_MAX_LINES];
static int           g_dirty_lines;

/* Request table. */
static cd_request    g_requests[CD_MAX_REQUESTS];
static unsigned long g_next_seq;
static int           g_pending;

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static int cd_line_lookup(unsigned long line_no)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_line_used[i] && g_line_no[i] == line_no)
            return i;
    }
    return -1;
}

/* Number of bytes of a device line that actually live inside the device. */
static size_t cd_line_dev_bytes(unsigned long line_no)
{
    unsigned long base = line_no * (unsigned long)CD_LINE_BYTES;
    size_t n;

    if (base >= (unsigned long)g_dev_size)
        return 0;
    n = g_dev_size - (size_t)base;
    if (n > (size_t)CD_LINE_BYTES)
        n = (size_t)CD_LINE_BYTES;
    return n;
}

/* Write a cached line back into the device memory (bounded by dev_size). */
static void cd_line_write_back(int slot)
{
    unsigned long base = g_line_no[slot] * (unsigned long)CD_LINE_BYTES;
    size_t n = cd_line_dev_bytes(g_line_no[slot]);

    if (n > 0)
        memcpy(g_dev_mem + base, g_line_data[slot], n);
}

/*
 * Allocate a cache slot for line_no.  Free slots are preferred; if the cache
 * is full the lowest-indexed dirty line is written back and its slot reused,
 * so a write never loses data and never needs to fail with -CD_ENOSPC.
 */
static int cd_line_alloc(void)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_line_used[i])
            return i;
    }
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_line_used[i]) {
            cd_line_write_back(i);
            g_line_used[i] = 0;
            g_line_no[i] = CD_NO_LINE;
            g_dirty_lines--;
            return i;
        }
    }
    return -1;
}

/* Read-for-ownership: device content now, then the caller overlays writes. */
static void cd_line_fill_from_dev(int slot, unsigned long line_no)
{
    unsigned long base = line_no * (unsigned long)CD_LINE_BYTES;
    size_t n = cd_line_dev_bytes(line_no);

    if (n > 0)
        memcpy(g_line_data[slot], g_dev_mem + base, n);
    if (n < (size_t)CD_LINE_BYTES)
        memset(g_line_data[slot] + n, 0, (size_t)CD_LINE_BYTES - n);
}

/* ------------------------------------------------------------------ */
/* lifecycle                                                          */
/* ------------------------------------------------------------------ */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    if (dev_mem == NULL || dev_size == 0) {
        g_dev_mem = NULL;
        g_dev_size = 0;
    } else {
        g_dev_mem = dev_mem;
        g_dev_size = dev_size;
    }

    for (i = 0; i < CD_NUM_REGS; i++)
        g_regs[i] = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_line_used[i] = 0;
        g_line_no[i] = CD_NO_LINE;
        memset(g_line_data[i], 0, (size_t)CD_LINE_BYTES);
    }
    g_dirty_lines = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_requests[i].fn = NULL;
        g_requests[i].arg = NULL;
        g_requests[i].seq = 0;
        g_requests[i].state = CD_REQ_FREE;
    }
    g_next_seq = 0;
    g_pending = 0;
}

/* ------------------------------------------------------------------ */
/* cache path                                                         */
/* ------------------------------------------------------------------ */

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = (unsigned char *)dst;
    unsigned char tmp[CD_LINE_BYTES];
    unsigned long done = 0;

    if (g_dev_mem == NULL || g_dev_size == 0)
        return -(long)CD_EFAULT;
    if (off > (unsigned long)g_dev_size || len > (unsigned long)g_dev_size - off)
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;
    if (out == NULL)
        return -(long)CD_EINVAL;

    while (done < len) {
        unsigned long pos   = off + done;
        unsigned long line  = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long inln  = pos % (unsigned long)CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - inln;
        int slot;

        if (chunk > len - done)
            chunk = len - done;

        slot = cd_line_lookup(line);
        if (slot >= 0) {
            memcpy(tmp, g_line_data[slot] + inln, (size_t)chunk);
        } else {
            /* Not dirty: the device's current byte wins (DMA is visible). */
            memcpy(tmp, g_dev_mem + pos, (size_t)chunk);
        }
        memcpy(out + done, tmp, (size_t)chunk);
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = (const unsigned char *)src;
    unsigned long done = 0;

    if (g_dev_mem == NULL || g_dev_size == 0)
        return -(long)CD_EFAULT;
    if (off > (unsigned long)g_dev_size || len > (unsigned long)g_dev_size - off)
        return -(long)CD_EFAULT;
    if (len == 0)
        return 0;
    if (in == NULL)
        return -(long)CD_EINVAL;

    while (done < len) {
        unsigned long pos   = off + done;
        unsigned long line  = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long inln  = pos % (unsigned long)CD_LINE_BYTES;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - inln;
        int slot;

        if (chunk > len - done)
            chunk = len - done;

        slot = cd_line_lookup(line);
        if (slot < 0) {
            slot = cd_line_alloc();
            if (slot < 0)
                return -(long)CD_ENOSPC;
            cd_line_fill_from_dev(slot, line);
            g_line_used[slot] = 1;
            g_line_no[slot] = line;
            g_dirty_lines++;
        }
        memcpy(g_line_data[slot] + inln, in + done, (size_t)chunk);
        done += chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    int batch[CD_MAX_REQUESTS];
    int order[CD_MAX_LINES];
    int nbatch = 0;
    int norder = 0;
    long written = 0;
    int i, j;

    if (g_dev_mem == NULL || g_dev_size == 0)
        return -(long)CD_EFAULT;

    /* Requests pending when this flush starts, in submission order. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].state == CD_REQ_PENDING)
            batch[nbatch++] = i;
    }
    for (i = 1; i < nbatch; i++) {
        int cur = batch[i];

        j = i - 1;
        while (j >= 0 && g_requests[batch[j]].seq > g_requests[cur].seq) {
            batch[j + 1] = batch[j];
            j--;
        }
        batch[j + 1] = cur;
    }

    /* Dirty lines, ascending line number. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_line_used[i])
            order[norder++] = i;
    }
    for (i = 1; i < norder; i++) {
        int cur = order[i];

        j = i - 1;
        while (j >= 0 && g_line_no[order[j]] > g_line_no[cur]) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = cur;
    }
    for (i = 0; i < norder; i++) {
        int slot = order[i];

        cd_line_write_back(slot);
        g_line_used[slot] = 0;
        g_line_no[slot] = CD_NO_LINE;
        g_dirty_lines--;
        written++;
    }

    /*
     * Complete the snapshot exactly once, in order.  Batch slots are marked
     * CD_REQ_DONE so that a re-entrant cd_submit() cannot reuse them and a
     * re-entrant cd_flush() cannot complete them again.  Requests submitted
     * from a callback stay CD_REQ_PENDING and are left for a later flush.
     */
    for (i = 0; i < nbatch; i++) {
        int id = batch[i];
        cd_done_fn fn = g_requests[id].fn;
        void *arg = g_requests[id].arg;

        g_requests[id].state = CD_REQ_DONE;
        if (fn != NULL)
            fn(id, arg);
        g_requests[id].state = CD_REQ_FREE;
        g_requests[id].fn = NULL;
        g_requests[id].arg = NULL;
        g_requests[id].seq = 0;
        g_pending--;
    }

    return written;
}

/* ------------------------------------------------------------------ */
/* device registers                                                   */
/* ------------------------------------------------------------------ */

static int cd_reg_valid(int reg)
{
    return reg >= CD_REG_CTRL && reg <= CD_REG_BLKNO;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_reg_valid(reg))
        return -(long)CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -(long)CD_EINVAL;
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_reg_valid(reg))
        return -(long)CD_EINVAL;
    return (long)g_regs[reg];
}

/* ------------------------------------------------------------------ */
/* requests                                                           */
/* ------------------------------------------------------------------ */

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].state == CD_REQ_FREE) {
            g_requests[i].fn = fn;
            g_requests[i].arg = arg;
            g_requests[i].seq = g_next_seq++;
            g_requests[i].state = CD_REQ_PENDING;
            g_pending++;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    return g_dirty_lines;
}

int cd_pending_requests(void)
{
    return g_pending;
}
