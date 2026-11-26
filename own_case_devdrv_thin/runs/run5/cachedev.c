/*
 * cachedev.c - block cache and register layer in front of a simulated device.
 *
 * Model implemented here
 * ----------------------
 * A cache line is associated with an aligned device range, but it only ever holds
 * bytes the driver has written and not yet flushed, plus a per-byte "written" flag.
 * Device memory itself is never mirrored in the cache, because the caller may change
 * it at any time (a DMA write): every byte that is not dirty is read straight out of
 * device memory, so cd_read always observes the current device content.
 *
 *   cd_read  : per byte, return the cached byte if that byte is dirty in a resident
 *              line, otherwise the byte currently in device memory.
 *   cd_write : never touches device memory; it only records bytes/masks in a line.
 *              The number of lines the range needs is computed up front, and if the
 *              fixed line table cannot hold them the call fails with -CD_ENOSPC
 *              without mutating anything.
 *   cd_flush : writes back the dirty bytes (only those bytes) of every resident line,
 *              clears the cache and then completes, once each and in submission
 *              order, every request that was pending when the flush started.
 *
 * All state lives in statics owned by this layer; no allocator, threads or signals.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS 4

typedef struct {
    unsigned char present;                 /* line is resident                 */
    unsigned char dirty;                   /* holds unflushed written bytes    */
    unsigned long off;                     /* line-aligned device offset       */
    unsigned char data[CD_LINE_BYTES];     /* bytes written by the driver      */
    unsigned char used[CD_LINE_BYTES];     /* which bytes of data are valid    */
} cd_line;

typedef struct {
    unsigned char used;
    int id;
    cd_done_fn fn;
    void *arg;
} cd_request;

typedef struct {
    unsigned char used;
    int id;
    cd_done_fn fn;
    void *arg;
} cd_done_slot;

static unsigned char *g_dev;                 /* NULL unless a device is registered */
static size_t g_size;

static cd_line g_lines[CD_MAX_LINES];
static cd_request g_requests[CD_MAX_REQUESTS];
static unsigned long g_regs[CD_NUM_REGS];
static int g_next_id;

/* ---------------------------------------------------------------- helpers */

static int cd_have_device(void) {
    return g_dev != NULL;
}

/* Is [off, off+len) fully inside the registered device? */
static int cd_range_ok(unsigned long off, unsigned long len) {
    if (g_dev == NULL) return 0;
    if (len == 0) return off <= (unsigned long)g_size;
    if (off > (unsigned long)g_size) return 0;
    if (len > (unsigned long)g_size - off) return 0;
    return 1;
}

static int cd_line_index(unsigned long line_off) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].present && g_lines[i].off == line_off) return i;
    }
    return -1;
}

static int cd_line_alloc(unsigned long line_off) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].present) {
            g_lines[i].present = 1;
            g_lines[i].dirty = 0;
            g_lines[i].off = line_off;
            memset(g_lines[i].used, 0, sizeof g_lines[i].used);
            return i;
        }
    }
    return -1;
}

static unsigned long cd_line_base(unsigned long off) {
    return (off / CD_LINE_BYTES) * CD_LINE_BYTES;
}

/* ------------------------------------------------------------- lifecycle */

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i;

    memset(g_lines, 0, sizeof g_lines);
    memset(g_requests, 0, sizeof g_requests);
    memset(g_regs, 0, sizeof g_regs);
    g_next_id = 0;

    for (i = 0; i < CD_MAX_LINES; i++) g_lines[i].present = 0;
    g_dev = dev_mem;
    g_size = dev_mem ? dev_size : 0;
}

/* ------------------------------------------------------------ cache path */

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *out = (unsigned char *)dst;
    unsigned long done = 0;

    if (dst == NULL) return -CD_EINVAL;
    if (!cd_range_ok(off, len)) return -CD_EFAULT;

    while (done < len) {
        unsigned long cur = off + done;
        unsigned long base = cd_line_base(cur);
        unsigned long inner = cur - base;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - inner;
        int idx;

        if (chunk > len - done) chunk = len - done;

        idx = cd_line_index(base);
        if (idx >= 0) {
            unsigned long i;
            for (i = 0; i < chunk; i++) {
                if (g_lines[idx].used[inner + i]) {
                    out[done + i] = g_lines[idx].data[inner + i];
                } else {
                    out[done + i] = g_dev[cur + i];
                }
            }
        } else {
            memcpy(out + done, g_dev + cur, (size_t)chunk);
        }
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first_line, last_line, l;
    unsigned long done = 0;
    int needed = 0;
    int avail = 0;
    int i;

    if (src == NULL) return -CD_EINVAL;
    if (!cd_range_ok(off, len)) return -CD_EFAULT;
    if (len == 0) return 0;

    /* How many resident lines does this range need?  Fail before mutating. */
    first_line = off / CD_LINE_BYTES;
    last_line = (off + len - 1) / CD_LINE_BYTES;
    if (last_line - first_line + 1 > (unsigned long)CD_MAX_LINES) return -CD_ENOSPC;

    for (l = first_line; l <= last_line; l++) {
        if (cd_line_index(l * (unsigned long)CD_LINE_BYTES) < 0) needed++;
    }
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].present) avail++;
    }
    if (needed > avail) return -CD_ENOSPC;

    while (done < len) {
        unsigned long cur = off + done;
        unsigned long base = cd_line_base(cur);
        unsigned long inner = cur - base;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - inner;
        int idx = cd_line_index(base);

        if (chunk > len - done) chunk = len - done;
        if (idx < 0) idx = cd_line_alloc(base);
        if (idx < 0) return -CD_ENOSPC; /* cannot happen after the pre-check */

        memcpy(g_lines[idx].data + inner, in + done, (size_t)chunk);
        {
            unsigned long i2;
            for (i2 = 0; i2 < chunk; i2++) g_lines[idx].used[inner + i2] = 1;
        }
        g_lines[idx].dirty = 1;
        done += chunk;
    }
    return (long)len;
}

long cd_flush(void) {
    cd_done_slot snap[CD_MAX_REQUESTS];
    int nsnap = 0;
    long written_back = 0;
    int i;

    if (!cd_have_device()) return -CD_EFAULT;

    /* Push dirty bytes out, then drop the cache contents. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_line *ln = &g_lines[i];
        unsigned long b;
        int any = 0;

        if (!ln->present || !ln->dirty) continue;
        for (b = 0; b < CD_LINE_BYTES; b++) {
            if (ln->used[b]) {
                unsigned long addr = ln->off + b;
                if (addr < (unsigned long)g_size) {
                    g_dev[addr] = ln->data[b];
                    any = 1;
                }
            }
        }
        if (any) written_back++;
        ln->present = 0;
        ln->dirty = 0;
    }

    /* Every request pending at the start of this flush is completed once, in
     * submission order.  Slots are released first so a callback may submit new
     * requests, which a later flush completes. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used) {
            snap[nsnap].used = 1;
            snap[nsnap].id = g_requests[i].id;
            snap[nsnap].fn = g_requests[i].fn;
            snap[nsnap].arg = g_requests[i].arg;
            nsnap++;
            g_requests[i].used = 0;
        }
    }
    for (i = 0; i < nsnap; i++) {
        if (snap[i].fn) snap[i].fn(snap[i].id, snap[i].arg);
    }

    return written_back;
}

/* ------------------------------------------------------------- registers */

long cd_reg_write(int reg, unsigned long value) {
    if (reg < 0 || reg >= CD_NUM_REGS) return -CD_EINVAL;
    /* the hardware is 32 bits wide and silently truncates */
    g_regs[reg] = value & 0xFFFFFFFFUL;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < 0 || reg >= CD_NUM_REGS) return -CD_EINVAL;
    return (long)g_regs[reg];
}

/* -------------------------------------------------------------- requests */

int cd_submit(cd_done_fn fn, void *arg) {
    int i;

    if (fn == NULL) return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_requests[i].used) {
            g_requests[i].used = 1;
            g_requests[i].id = g_next_id++;
            g_requests[i].fn = fn;
            g_requests[i].arg = arg;
            return g_requests[i].id;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].present && g_lines[i].dirty) n++;
    }
    return n;
}

int cd_pending_requests(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used) n++;
    }
    return n;
}
