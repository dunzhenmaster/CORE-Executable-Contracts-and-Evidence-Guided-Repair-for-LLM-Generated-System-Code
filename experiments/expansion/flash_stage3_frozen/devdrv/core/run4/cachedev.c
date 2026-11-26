/*
 * cachedev.c - write-back block cache plus 32-bit device registers in front of
 * a caller-owned simulated device, with completion requests.
 *
 * Invariants kept by this implementation:
 *   - The cache holds ONLY dirty lines (lines written by the driver and not yet
 *     flushed). Reads never populate it; a read of a byte whose line is dirty
 *     returns the cached byte, otherwise the device's current byte.
 *   - A partial-line write is read-for-ownership: the line is first loaded from
 *     the device, then the written bytes are overlaid.
 *   - No byte outside [dev_mem, dev_mem + dev_size) is ever touched.
 *   - All bookkeeping lives in statics; no allocation, threads, signals,
 *     atomics or filesystem access.
 */

#include "cachedev.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

#define CD_NREGS 4

typedef struct {
    int valid;                     /* slot currently holds a dirty line */
    unsigned long no;              /* line number = byte offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

static cd_line cd_lines[CD_MAX_LINES];
static unsigned long cd_victim;    /* round-robin eviction hint */

static uint32_t cd_regs[CD_NREGS];

static cd_done_fn cd_req_fn[CD_MAX_REQUESTS];
static void *cd_req_arg[CD_MAX_REQUESTS];
static unsigned char cd_req_used[CD_MAX_REQUESTS];
static unsigned long cd_req_seq[CD_MAX_REQUESTS];
static unsigned long cd_seq_counter;

static unsigned char *cd_mem;
static size_t cd_size;

/* ---------------------------------------------------------------- helpers */

static int cd_have_device(void) {
    return cd_mem != NULL && cd_size != 0;
}

/* True when [off, off + len) lies entirely inside the registered device. */
static int cd_range_ok(unsigned long off, unsigned long len) {
    if (!cd_have_device())
        return 0;
    if (off > (unsigned long)cd_size)
        return 0;
    if (len > (unsigned long)cd_size - off)
        return 0;
    return 1;
}

/* Number of device bytes belonging to line `no` (the tail line may be short). */
static unsigned long cd_line_len(unsigned long no) {
    unsigned long line_off = no * CD_LINE_BYTES;
    unsigned long n = (unsigned long)cd_size - line_off;
    return n > CD_LINE_BYTES ? CD_LINE_BYTES : n;
}

static int cd_find(unsigned long no) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid && cd_lines[i].no == no)
            return i;
    }
    return -1;
}

/* Copy a dirty line's full (in-device) content out to device memory. */
static void cd_write_back(int idx) {
    unsigned long line_off = cd_lines[idx].no * CD_LINE_BYTES;
    size_t n = (size_t)cd_line_len(cd_lines[idx].no);
    memcpy(cd_mem + line_off, cd_lines[idx].data, n);
}

/*
 * Return a cache slot holding line `no`, loading it from the device first
 * (read-for-ownership). If no slot is free, one dirty line is written back and
 * reused, so written data is never lost.
 */
static int cd_alloc(unsigned long no) {
    int idx = cd_find(no);
    int i;

    if (idx >= 0)
        return idx;

    idx = -1;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!cd_lines[i].valid) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        idx = (int)(cd_victim % CD_MAX_LINES);
        cd_victim = (cd_victim + 1) % CD_MAX_LINES;
        cd_write_back(idx);
        cd_lines[idx].valid = 0;
    }

    cd_lines[idx].no = no;
    memset(cd_lines[idx].data, 0, sizeof cd_lines[idx].data);
    memcpy(cd_lines[idx].data, cd_mem + no * CD_LINE_BYTES,
           (size_t)cd_line_len(no));
    cd_lines[idx].valid = 1;
    return idx;
}

/* ------------------------------------------------------------ cache paths */

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *d = (unsigned char *)dst;
    long total;

    if (!cd_have_device())
        return -CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;                     /* no-op success, dst not validated */
    if (dst == NULL)
        return -CD_EINVAL;

    total = (long)len;
    while (len > 0) {
        unsigned long no = off / CD_LINE_BYTES;
        unsigned long in_line = off % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int idx;

        if (chunk > len)
            chunk = len;

        idx = cd_find(no);
        if (idx >= 0)
            memcpy(d, cd_lines[idx].data + in_line, (size_t)chunk);
        else
            memcpy(d, cd_mem + off, (size_t)chunk);  /* misses are not cached */

        d += chunk;
        off += chunk;
        len -= chunk;
    }
    return total;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *s = (const unsigned char *)src;
    long total;

    if (!cd_have_device())
        return -CD_EFAULT;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;            /* nothing is dirtied */
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    total = (long)len;
    while (len > 0) {
        unsigned long no = off / CD_LINE_BYTES;
        unsigned long in_line = off % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int idx;

        if (chunk > len)
            chunk = len;

        idx = cd_alloc(no);           /* loads the untouched bytes first */
        if (idx < 0)
            return -CD_ENOSPC;
        memcpy(cd_lines[idx].data + in_line, s, (size_t)chunk);

        s += chunk;
        off += chunk;
        len -= chunk;
    }
    return total;
}

long cd_flush(void) {
    int order[CD_MAX_LINES];
    int order_n = 0;
    int snap_id[CD_MAX_REQUESTS];
    unsigned long snap_seq[CD_MAX_REQUESTS];
    int snap_n = 0;
    long flushed = 0;
    int i, k;

    if (!cd_have_device())
        return -CD_EFAULT;

    /* Requests pending at flush start, in submission order (small insertion
     * sort on the per-slot submission sequence number). */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        int j;
        if (!cd_req_used[i])
            continue;
        j = snap_n;
        while (j > 0 && snap_seq[j - 1] > cd_req_seq[i]) {
            snap_seq[j] = snap_seq[j - 1];
            snap_id[j] = snap_id[j - 1];
            j--;
        }
        snap_id[j] = i;
        snap_seq[j] = cd_req_seq[i];
        snap_n++;
    }

    /* Write back dirty lines in ascending line order; drop them afterwards. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        int j;
        if (!cd_lines[i].valid)
            continue;
        j = order_n;
        while (j > 0 && cd_lines[order[j - 1]].no > cd_lines[i].no) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
        order_n++;
    }
    for (k = 0; k < order_n; k++) {
        int idx = order[k];
        cd_write_back(idx);
        cd_lines[idx].valid = 0;
        flushed++;
    }

    /* Complete the snapshot exactly once, tolerating re-entrant callbacks.
     * A slot is released before its callback runs, so a request submitted from
     * inside a callback takes a free slot and is served by a later flush. */
    for (k = 0; k < snap_n; k++) {
        int id = snap_id[k];
        cd_done_fn fn;
        void *arg;

        if (!cd_req_used[id] || cd_req_seq[id] != snap_seq[k])
            continue;                 /* already completed re-entrantly */
        fn = cd_req_fn[id];
        arg = cd_req_arg[id];
        cd_req_used[id] = 0;
        cd_req_fn[id] = NULL;
        cd_req_arg[id] = NULL;
        cd_req_seq[id] = 0;
        if (fn != NULL)
            fn(id, arg);
    }

    return flushed;
}

/* -------------------------------------------------------- device registers */

static int cd_reg_valid(int reg) {
    return reg >= CD_REG_CTRL && reg <= CD_REG_BLKNO;
}

long cd_reg_write(int reg, unsigned long value) {
    if (!cd_reg_valid(reg))
        return -CD_EINVAL;
#if ULONG_MAX > 0xFFFFFFFFUL
    if (value > (unsigned long)UINT32_MAX)
        return -CD_EINVAL;            /* never let the hardware truncate */
#endif
    cd_regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg) {
    if (!cd_reg_valid(reg))
        return -CD_EINVAL;
    return (long)(uint32_t)cd_regs[reg];  /* zero extended, never negative */
}

/* ------------------------------------------------------------------ requests */

int cd_submit(cd_done_fn fn, void *arg) {
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_req_used[i]) {
            cd_req_used[i] = 1;
            cd_req_fn[i] = fn;
            cd_req_arg[i] = arg;
            cd_seq_counter++;
            cd_req_seq[i] = cd_seq_counter;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int i, n = 0;

    if (!cd_have_device())
        return 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].valid)
            n++;
    }
    return n;
}

int cd_pending_requests(void) {
    int i, n = 0;

    if (!cd_have_device())
        return 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_req_used[i])
            n++;
    }
    return n;
}

/* --------------------------------------------------------------------- init */

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i;

    cd_mem = dev_mem;
    cd_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++) {
        cd_lines[i].valid = 0;
        cd_lines[i].no = 0;
        memset(cd_lines[i].data, 0, sizeof cd_lines[i].data);
    }
    cd_victim = 0;

    for (i = 0; i < CD_NREGS; i++)
        cd_regs[i] = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        cd_req_fn[i] = NULL;
        cd_req_arg[i] = NULL;
        cd_req_used[i] = 0;
        cd_req_seq[i] = 0;
    }
    cd_seq_counter = 0;
}
