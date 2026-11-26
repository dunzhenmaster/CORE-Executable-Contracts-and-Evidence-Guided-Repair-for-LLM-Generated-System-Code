/*
 * cachedev.c - write-back block cache + 32-bit device registers + request
 * completion layer in front of a simulated device.
 *
 * Implemented against contract.md and task/SPEC.md, using only the
 * declarations of task/cachedev.h.  All bookkeeping lives in fixed static
 * tables owned by this module; no allocator, threads, signals or atomics.
 */
#include "cachedev.h"
#include <string.h>

/* Registered device region. */
static unsigned char *dev_mem;
static size_t dev_size;

/* Dirty-line cache: a slot holds exactly one whole line, and only while it
 * is dirty.  A free slot is one with dirty == 0. */
struct line_slot {
    unsigned long line;               /* line number */
    unsigned char data[CD_LINE_BYTES];
    int dirty;
};
static struct line_slot cache[CD_MAX_LINES];

/* Architecturally 32-bit device registers. */
static unsigned long regs[4];

/* Pending completion requests. */
struct req_slot {
    cd_done_fn fn;
    void *arg;
    unsigned long seq;                /* submission order */
    int in_batch;                     /* being completed by a flush in progress */
};
static struct req_slot reqs[CD_MAX_REQUESTS];
static unsigned long next_seq;

void cd_init(unsigned char *m, size_t sz) {
    int i;
    dev_mem = m;
    dev_size = sz;
    for (i = 0; i < CD_MAX_LINES; i++)
        cache[i].dirty = 0;
    for (i = 0; i < 4; i++)
        regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        reqs[i].fn = NULL;
        reqs[i].in_batch = 0;
    }
    next_seq = 0;
}

/* Overflow-safe check that [off, off+len) lies inside the device. */
static int in_range(unsigned long off, unsigned long len) {
    return off <= dev_size && len <= dev_size - off;
}

static struct line_slot *find_line(unsigned long line) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++)
        if (cache[i].dirty && cache[i].line == line)
            return &cache[i];
    return NULL;
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *d = dst;
    unsigned long i = 0;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;
    if (!in_range(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;                     /* no-op success: dst not examined */
    if (dst == NULL)
        return -CD_EINVAL;

    while (i < len) {
        unsigned long line = (off + i) / CD_LINE_BYTES;
        unsigned long boff = (off + i) % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - boff;
        struct line_slot *s;

        if (chunk > len - i)
            chunk = len - i;
        s = find_line(line);
        if (s != NULL)
            /* dirty line: every byte comes from the cache */
            memcpy(d + i, s->data + boff, chunk);
        else
            /* clean line: the device's current byte (sees DMA writes) */
            memcpy(d + i, dev_mem + off + i, chunk);
        i += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *s = src;
    unsigned long first, last, ln, i = 0, need = 0, free_n = 0;
    int k;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;
    if (!in_range(off, len))
        return -CD_EFAULT;            /* reject whole range: no partial dirtying */
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    /* Count how many not-yet-cached lines this write touches, and how many
     * slots are free.  If it cannot all be cached, fail with the cache
     * completely unchanged. */
    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;
    for (ln = first; ln <= last; ln++)
        if (find_line(ln) == NULL)
            need++;
    for (k = 0; k < CD_MAX_LINES; k++)
        if (!cache[k].dirty)
            free_n++;
    if (need > free_n)
        return -CD_ENOSPC;

    while (i < len) {
        unsigned long line = (off + i) / CD_LINE_BYTES;
        unsigned long boff = (off + i) % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - boff;
        struct line_slot *slot = find_line(line);

        if (chunk > len - i)
            chunk = len - i;
        if (slot == NULL) {
            /* Allocate a slot and read for ownership: the new line's
             * content starts from the device's current bytes (only the
             * bytes that lie inside the device). */
            unsigned long base = line * CD_LINE_BYTES;
            unsigned long n = CD_LINE_BYTES;

            if (n > dev_size - base)
                n = dev_size - base;
            for (k = 0; k < CD_MAX_LINES; k++) {
                if (!cache[k].dirty) {
                    slot = &cache[k];
                    break;
                }
            }
            slot->line = line;
            slot->dirty = 1;
            memcpy(slot->data, dev_mem + base, n);
        }
        memcpy(slot->data + boff, s + i, chunk);
        i += chunk;
    }
    return (long)len;
}

long cd_flush(void) {
    long flushed = 0;
    int batch[CD_MAX_REQUESTS];
    int n = 0, a, b, k;

    if (dev_mem == NULL || dev_size == 0)
        return -CD_EFAULT;

    /* 1. Write back every dirty line, ascending line number, then drop it
     *    (only the bytes inside the device are written). */
    for (;;) {
        struct line_slot *best = NULL;

        for (k = 0; k < CD_MAX_LINES; k++)
            if (cache[k].dirty &&
                (best == NULL || cache[k].line < best->line))
                best = &cache[k];
        if (best == NULL)
            break;
        {
            unsigned long base = best->line * CD_LINE_BYTES;
            unsigned long n = CD_LINE_BYTES;

            if (n > dev_size - base)
                n = dev_size - base;
            memcpy(dev_mem + base, best->data, n);
        }
        best->dirty = 0;
        flushed++;
    }

    /* 2. Snapshot the requests pending at flush start, in submission order.
     *    in_batch reserves their slots against re-use until this flush
     *    completes them. */
    for (k = 0; k < CD_MAX_REQUESTS; k++)
        if (reqs[k].fn != NULL) {
            reqs[k].in_batch = 1;
            batch[n++] = k;
        }
    for (a = 0; a < n; a++)
        for (b = a + 1; b < n; b++)
            if (reqs[batch[b]].seq < reqs[batch[a]].seq) {
                int t = batch[a];
                batch[a] = batch[b];
                batch[b] = t;
            }

    /* 3. Complete each one exactly once.  The slot is freed before the
     *    callback runs, so a re-entrant cd_submit may reuse it; requests
     *    submitted from inside callbacks are left for a later flush (a
     *    nested flush only sees slots with in_batch == 0). */
    for (a = 0; a < n; a++) {
        int s = batch[a];

        if (reqs[s].fn != NULL && reqs[s].in_batch) {
            cd_done_fn f = reqs[s].fn;
            void *arg = reqs[s].arg;

            reqs[s].fn = NULL;
            reqs[s].in_batch = 0;
            f(s, arg);
        }
    }
    return flushed;
}

long cd_reg_write(int reg, unsigned long value) {
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    /* The register is architecturally 32 bits: reject wider values instead
     * of letting the hardware truncate them. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)(regs[reg] & 0xFFFFFFFFUL);
}

int cd_submit(cd_done_fn fn, void *arg) {
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].fn == NULL) {
            reqs[i].fn = fn;
            reqs[i].arg = arg;
            reqs[i].seq = next_seq++;
            reqs[i].in_batch = 0;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (cache[i].dirty)
            n++;
    return n;
}

int cd_pending_requests(void) {
    int i, n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (reqs[i].fn != NULL)
            n++;
    return n;
}
