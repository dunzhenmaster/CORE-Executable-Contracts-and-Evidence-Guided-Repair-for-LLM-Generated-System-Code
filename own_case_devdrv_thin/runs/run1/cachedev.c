/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * Everything lives in fixed tables owned by this layer: CD_MAX_LINES cache
 * lines, four 32-bit device registers and CD_MAX_REQUESTS completion requests.
 * No allocation, no threads, no signals.
 *
 * Cache line contents are tracked per byte: `written` is a bitmask of the bytes
 * the driver has written into the line since its last writeback.  A read of a
 * byte whose bit is set comes from the line, every other byte comes straight
 * from device memory, so a DMA write by the caller is observed for all bytes the
 * driver has not written.
 *
 * cd_write allocates in two phases: it first checks that every line it needs can
 * be placed (reusing only free or already-clean slots) and only then commits, so
 * a write that cannot be cached leaves the cache untouched.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NREGS 4

typedef struct {
    int valid;                     /* slot holds cached content for `lno`      */
    int dirty;                     /* has bytes written but not yet flushed    */
    unsigned long lno;             /* device line number (byte / CD_LINE_BYTES)*/
    unsigned long long written;    /* bit i set: byte i was written by driver  */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    int used;
    long id;
    cd_done_fn fn;
    void *arg;
} cd_req_t;

static unsigned char *g_mem;
static unsigned long g_size;
static int g_registered;

static cd_line_t g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_NREGS];
static cd_req_t g_reqs[CD_MAX_REQUESTS];
static long g_next_id;

/* ------------------------------------------------------------------ helpers */

static int cd_slot_of(unsigned long lno) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].lno == lno)
            return i;
    }
    return -1;
}

/* Range check: true when [off, off+len) lies inside the registered device. */
static int cd_range_ok(unsigned long off, unsigned long len) {
    if (off > g_size)
        return 0;
    if (len > g_size - off)
        return 0;
    return 1;
}

static int cd_in_needed(const int *islot, int n, int slot) {
    int k;
    for (k = 0; k < n; k++) {
        if (islot[k] == slot)
            return 1;
    }
    return 0;
}

/* --------------------------------------------------------------------- init */

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i;

    g_mem = dev_mem;
    g_size = (unsigned long)dev_size;
    g_registered = (dev_mem != NULL && dev_size > 0) ? 1 : 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].dirty = 0;
        g_lines[i].lno = 0;
        g_lines[i].written = 0ULL;
        memset(g_lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < CD_NREGS; i++)
        g_regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].id = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
    g_next_id = 0;
}

/* ---------------------------------------------------------------- cache path */

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *out = (unsigned char *)dst;
    unsigned long i;

    if (!g_registered)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;

    for (i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long lno = addr / CD_LINE_BYTES;
        unsigned idx = (unsigned)(addr % CD_LINE_BYTES);
        int s = cd_slot_of(lno);

        if (s >= 0 && ((g_lines[s].written >> idx) & 1ULL))
            out[i] = g_lines[s].data[idx];
        else
            out[i] = g_mem[addr];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *in = (const unsigned char *)src;
    unsigned long first, last, nl, i;
    int islot[CD_MAX_LINES];
    int taken[CD_MAX_LINES];
    int nalloc = 0, avail = 0, k, s;

    if (!g_registered)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;
    nl = last - first + 1;
    if (nl > CD_MAX_LINES)
        return -CD_ENOSPC;

    /* Phase 1: find the slot of every line the write touches. */
    for (k = 0; k < (int)nl; k++) {
        islot[k] = cd_slot_of(first + (unsigned long)k);
        if (islot[k] < 0)
            nalloc++;
    }

    if (nalloc > 0) {
        /* Slots we may reuse: free ones, and clean lines the write does not
         * need.  A dirty line must not be dropped: its bytes are not yet in
         * device memory and cd_write may not change device memory. */
        for (s = 0; s < CD_MAX_LINES; s++) {
            if (!g_lines[s].valid) {
                avail++;
            } else if (!g_lines[s].dirty && !cd_in_needed(islot, (int)nl, s)) {
                avail++;
            }
        }
        if (nalloc > avail)
            return -CD_ENOSPC;

        /* Phase 2: nothing can fail from here on. */
        for (s = 0; s < CD_MAX_LINES; s++)
            taken[s] = 0;

        for (k = 0; k < (int)nl; k++) {
            if (islot[k] >= 0)
                continue;
            s = -1;
            /* prefer a free slot ... */
            {
                int j;
                for (j = 0; j < CD_MAX_LINES; j++) {
                    if (taken[j] || g_lines[j].valid)
                        continue;
                    s = j;
                    break;
                }
            }
            /* ... otherwise a clean line this write does not need */
            if (s < 0) {
                int j;
                for (j = 0; j < CD_MAX_LINES; j++) {
                    if (taken[j] || !g_lines[j].valid || g_lines[j].dirty)
                        continue;
                    if (cd_in_needed(islot, (int)nl, j))
                        continue;
                    s = j;
                    break;
                }
            }
            if (s < 0)
                return -CD_ENOSPC; /* unreachable: avail was enough */

            g_lines[s].valid = 1;
            g_lines[s].dirty = 0;
            g_lines[s].lno = first + (unsigned long)k;
            g_lines[s].written = 0ULL;
            memset(g_lines[s].data, 0, CD_LINE_BYTES);
            islot[k] = s;
            taken[s] = 1;
        }
    }

    for (i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned idx = (unsigned)(addr % CD_LINE_BYTES);
        s = islot[(int)(addr / CD_LINE_BYTES - first)];

        g_lines[s].data[idx] = in[i];
        g_lines[s].written |= (1ULL << idx);
        g_lines[s].dirty = 1;
    }
    return (long)len;
}

long cd_flush(void) {
    int snap[CD_MAX_REQUESTS];
    long snap_id[CD_MAX_REQUESTS];
    int n = 0, i, j, s;
    long flushed = 0;

    if (!g_registered)
        return -CD_EFAULT;

    /* Write back every dirty line first, so device memory holds the driver's
     * bytes and the callback below sees a clean cache. */
    for (s = 0; s < CD_MAX_LINES; s++) {
        unsigned long base;
        if (!g_lines[s].valid || !g_lines[s].dirty)
            continue;
        base = g_lines[s].lno * (unsigned long)CD_LINE_BYTES;
        for (i = 0; i < CD_LINE_BYTES; i++) {
            if ((g_lines[s].written >> i) & 1ULL)
                g_mem[base + (unsigned long)i] = g_lines[s].data[i];
        }
        g_lines[s].written = 0ULL;
        g_lines[s].dirty = 0;
        flushed++;
    }

    /* Snapshot the requests pending right now, in submission order.  Requests
     * submitted by a callback are not part of this flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used)
            continue;
        snap[n] = i;
        snap_id[n] = g_reqs[i].id;
        n++;
    }
    for (i = 1; i < n; i++) { /* insertion sort by id: submission order */
        int slot = snap[i];
        long id = snap_id[i];
        j = i - 1;
        while (j >= 0 && snap_id[j] > id) {
            snap[j + 1] = snap[j];
            snap_id[j + 1] = snap_id[j];
            j--;
        }
        snap[j + 1] = slot;
        snap_id[j + 1] = id;
    }

    for (i = 0; i < n; i++) {
        cd_done_fn fn;
        void *arg;
        s = snap[i];
        if (!g_reqs[s].used || g_reqs[s].id != snap_id[i])
            continue; /* already completed, e.g. by a nested flush */
        fn = g_reqs[s].fn;
        arg = g_reqs[s].arg;
        g_reqs[s].used = 0;      /* retire before the callback: fire once */
        g_reqs[s].fn = NULL;
        g_reqs[s].arg = NULL;
        fn((int)snap_id[i], arg);
    }

    return flushed;
}

/* ---------------------------------------------------------------- registers */

long cd_reg_write(int reg, unsigned long value) {
    if (!g_registered)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    g_regs[reg] = value & 0xFFFFFFFFUL; /* the hardware keeps 32 bits */
    return 0;
}

long cd_reg_read(int reg) {
    if (!g_registered)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)g_regs[reg];
}

/* ----------------------------------------------------------------- requests */

int cd_submit(cd_done_fn fn, void *arg) {
    int s = -1, i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            s = i;
            break;
        }
    }
    if (s < 0)
        return -1;

    g_reqs[s].used = 1;
    g_reqs[s].fn = fn;
    g_reqs[s].arg = arg;
    g_reqs[s].id = g_next_id++;
    return (int)g_reqs[s].id;
}

/* ------------------------------------------------------------------ queries */

int cd_dirty_lines(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].dirty)
            n++;
    }
    return n;
}

int cd_pending_requests(void) {
    int i, n = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            n++;
    }
    return n;
}
