#include "cachedev.h"

#include <stdint.h>
#include <string.h>

#define CD_NREGS (CD_REG_BLKNO + 1)

/* ---------------- statics owned by the layer ---------------- */

static unsigned char *dev_mem;
static unsigned long dev_size;
static int dev_valid;

struct cache_line {
    int dirty;
    unsigned long line;               /* device line number (byte offset = line * CD_LINE_BYTES) */
    unsigned char data[CD_LINE_BYTES];
};

static struct cache_line lines[CD_MAX_LINES];

static uint32_t regs[CD_NREGS];

struct request_slot {
    cd_done_fn fn;
    void *arg;
    int pending;                       /* 0 = free, 1 = pending, 2 = claimed by a flush in progress */
};

static struct request_slot reqs[CD_MAX_REQUESTS];

/* ---------------- helpers ---------------- */

static int find_line(unsigned long l) {
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (lines[i].dirty && lines[i].line == l)
            return i;
    return -1;
}

/* Load a device line into a free cache slot and mark it dirty.
 * Caller must have verified capacity. */
static int alloc_line(unsigned long l) {
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].dirty) {
            lines[i].dirty = 1;
            lines[i].line = l;
            unsigned long base = l * CD_LINE_BYTES;
            if (base < dev_size) {
                unsigned long n = CD_LINE_BYTES;
                if (n > dev_size - base)
                    n = dev_size - base;
                memcpy(lines[i].data, dev_mem + base, n);
                if (n < CD_LINE_BYTES)
                    memset(lines[i].data + n, 0, CD_LINE_BYTES - n);
            } else {
                memset(lines[i].data, 0, CD_LINE_BYTES);
            }
            return i;
        }
    }
    return -1; /* unreachable: capacity checked before allocation */
}

/* ---------------- API ---------------- */

void cd_init(unsigned char *dev, size_t size) {
    dev_mem = dev;
    dev_size = (unsigned long)size;
    dev_valid = (dev != NULL);
    for (int i = 0; i < CD_MAX_LINES; i++) {
        lines[i].dirty = 0;
        lines[i].line = 0;
        memset(lines[i].data, 0, sizeof lines[i].data);
    }
    for (int i = 0; i < CD_NREGS; i++)
        regs[i] = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        reqs[i].fn = NULL;
        reqs[i].arg = NULL;
        reqs[i].pending = 0;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *d = dst;
    if (!dev_valid) return -CD_EFAULT;
    if (d == NULL) return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off) return -CD_EFAULT;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long l = pos / CD_LINE_BYTES;
        unsigned int b = (unsigned int)(pos % CD_LINE_BYTES);
        int slot = find_line(l);
        d[i] = (slot >= 0) ? lines[slot].data[b] : dev_mem[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *s = src;
    if (!dev_valid) return -CD_EFAULT;
    if (s == NULL) return -CD_EINVAL;
    if (off > dev_size || len > dev_size - off) return -CD_EFAULT;
    if (len == 0) return 0;

    unsigned long first = off / CD_LINE_BYTES;
    unsigned long last = (off + len - 1) / CD_LINE_BYTES;

    /* Capacity check first: a failed write must leave the cache unchanged. */
    unsigned long new_lines = 0;
    for (unsigned long l = first; l <= last; l++)
        if (find_line(l) < 0)
            new_lines++;
    unsigned long dirty = 0;
    for (int i = 0; i < CD_MAX_LINES; i++)
        dirty += (unsigned long)lines[i].dirty;
    if (dirty + new_lines > (unsigned long)CD_MAX_LINES)
        return -CD_ENOSPC;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long l = pos / CD_LINE_BYTES;
        unsigned int b = (unsigned int)(pos % CD_LINE_BYTES);
        int slot = find_line(l);
        if (slot < 0)
            slot = alloc_line(l);
        lines[slot].data[b] = s[i];
    }
    return (long)len;
}

long cd_flush(void) {
    if (!dev_valid) return -CD_EFAULT;

    long written = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].dirty) {
            unsigned long base = lines[i].line * CD_LINE_BYTES;
            unsigned long n = CD_LINE_BYTES;
            if (n > dev_size - base)
                n = dev_size - base;
            memcpy(dev_mem + base, lines[i].data, n);
            lines[i].dirty = 0;
            written++;
        }
    }

    /* Complete every request that was pending when the flush started.
     * Claim them all first so requests submitted from inside a callback
     * are left for a later flush. */
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        if (reqs[i].pending == 1)
            reqs[i].pending = 2;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].pending == 2) {
            cd_done_fn fn = reqs[i].fn;
            void *arg = reqs[i].arg;
            reqs[i].fn = NULL;
            reqs[i].arg = NULL;
            reqs[i].pending = 0;
            if (fn)
                fn(i, arg);
        }
    }
    return written;
}

long cd_reg_write(int reg, unsigned long value) {
    if (!dev_valid) return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS) return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL) return -CD_EINVAL;
    regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg) {
    if (!dev_valid) return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS) return -CD_EINVAL;
    return (long)regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].pending == 0) {
            reqs[i].fn = fn;
            reqs[i].arg = arg;
            reqs[i].pending = 1;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int n = 0;
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (lines[i].dirty)
            n++;
    return n;
}

int cd_pending_requests(void) {
    int n = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        if (reqs[i].pending != 0)
            n++;
    return n;
}
