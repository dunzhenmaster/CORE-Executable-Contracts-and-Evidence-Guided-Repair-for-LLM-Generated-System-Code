/*
 * cachedev.c -- block cache and register layer in front of a simulated device.
 *
 * Implements the contract in cachedev.h (see also SPEC.md / contract.md):
 *  - a write-back cache holding ONLY dirty lines; cd_read never fills the
 *    cache, and a partial-line write is read-for-ownership (the cached line
 *    equals the device's current content plus the bytes this write covers);
 *  - when the cache is full, one dirty line is written back and reused so no
 *    written data is ever lost;
 *  - device registers are 32 bits wide: wider values are rejected in
 *    software instead of being silently truncated by the hardware;
 *  - cd_flush() writes dirty lines back in ascending line number and then
 *    completes, in submission order and exactly once, every request that
 *    was pending when the flush started; callbacks may re-enter the driver
 *    and requests submitted from inside a callback are completed by a later
 *    flush.
 *
 * All bookkeeping lives in fixed tables and statics owned by this layer.
 * No system allocator, no threads, no signals, no atomics.
 */

#include "cachedev.h"

typedef struct {
    int valid;                 /* 1 == slot holds a dirty line */
    unsigned long line_index;  /* device line number (byte offset / 64) */
    unsigned char data[CD_LINE_BYTES];
} cache_line_t;

typedef struct {
    cd_done_fn fn;
    void *arg;
    unsigned long seq;         /* submission order */
} request_t;

/* ---- static state owned by the layer ---- */
static unsigned char *dev_mem;
static size_t dev_size;

static cache_line_t lines[CD_MAX_LINES];
static int dirty_count;

static unsigned long regs[4];

static request_t reqs[CD_MAX_REQUESTS];
static int req_pending[CD_MAX_REQUESTS];
static unsigned long next_seq;

static int device_present(void)
{
    return dev_mem != NULL && dev_size > 0;
}

/* Index of the slot caching `line_index`, or -1. */
static int find_dirty_line(unsigned long line_index)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid && lines[i].line_index == line_index)
            return i;
    }
    return -1;
}

/* Write one cached line back to device memory. Only the part of the line
 * that lies inside the device is written, so a device whose size is not a
 * multiple of CD_LINE_BYTES is never accessed past its end. */
static void writeback_line(int slot)
{
    unsigned long line_index = lines[slot].line_index;
    size_t base = (size_t)line_index * CD_LINE_BYTES;
    size_t n = dev_size - base;
    size_t i;

    if (n > CD_LINE_BYTES)
        n = CD_LINE_BYTES;
    for (i = 0; i < n; i++)
        dev_mem[base + i] = lines[slot].data[i];
}

/* Allocate a slot for `line_index`, first loading the line's current device
 * content (read-for-ownership). If the cache is full, one dirty line is
 * written back and its slot reused, so written data is never lost. */
static int alloc_line(unsigned long line_index)
{
    int slot = -1;
    size_t base = (size_t)line_index * CD_LINE_BYTES;
    size_t n = dev_size - base;
    size_t i;
    int j;

    for (j = 0; j < CD_MAX_LINES; j++) {
        if (!lines[j].valid) {
            slot = j;
            break;
        }
    }
    if (slot < 0) {
        for (j = 0; j < CD_MAX_LINES; j++) {
            if (lines[j].valid) {
                slot = j;
                break;
            }
        }
        if (slot < 0)
            return -1; /* unreachable: dirty_count is consistent */
        writeback_line(slot);
        lines[slot].valid = 0;
        dirty_count--;
    }

    if (n > CD_LINE_BYTES)
        n = CD_LINE_BYTES;
    for (i = 0; i < n; i++)
        lines[slot].data[i] = dev_mem[base + i];
    for (i = n; i < CD_LINE_BYTES; i++)
        lines[slot].data[i] = 0;

    lines[slot].valid = 1;
    lines[slot].line_index = line_index;
    dirty_count++;
    return slot;
}

void cd_init(unsigned char *mem, size_t size)
{
    int i;

    dev_mem = mem;
    dev_size = size;

    for (i = 0; i < CD_MAX_LINES; i++)
        lines[i].valid = 0;
    dirty_count = 0;

    for (i = CD_REG_CTRL; i <= CD_REG_BLKNO; i++)
        regs[i] = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        reqs[i].fn = NULL;
        reqs[i].arg = NULL;
        req_pending[i] = 0;
    }
    next_seq = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (!device_present())
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (off > (unsigned long)dev_size || len > (unsigned long)dev_size - off)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;

    for (i = 0; i < len; i++) {
        unsigned long pos = off + i;
        int slot = find_dirty_line(pos / CD_LINE_BYTES);

        if (slot >= 0)
            d[i] = lines[slot].data[pos % CD_LINE_BYTES];
        else
            d[i] = dev_mem[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first;
    unsigned long last;
    unsigned long line;

    if (!device_present())
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (off > (unsigned long)dev_size || len > (unsigned long)dev_size - off)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;

    first = off / CD_LINE_BYTES;
    last = (off + len - 1) / CD_LINE_BYTES;
    for (line = first; line <= last; line++) {
        unsigned long base = line * CD_LINE_BYTES;
        unsigned long lo = base;
        unsigned long hi = base + CD_LINE_BYTES;
        unsigned long b;
        int slot = find_dirty_line(line);

        if (slot < 0) {
            slot = alloc_line(line);
            if (slot < 0)
                return -CD_ENOSPC; /* cache untouched on this path */
        }
        if (lo < off)
            lo = off;
        if (hi > off + len)
            hi = off + len;
        for (b = lo; b < hi; b++)
            lines[slot].data[b - base] = s[b - off];
    }
    return (long)len;
}

long cd_flush(void)
{
    int order[CD_MAX_REQUESTS];
    int nr = 0;
    int dirty_slots[CD_MAX_LINES];
    int nd = 0;
    int i, j;

    if (!device_present())
        return -CD_EFAULT;

    /* Snapshot the requests pending when the flush starts. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_pending[i])
            order[nr++] = i;
    }
    for (i = 1; i < nr; i++) {
        int key = order[i];

        j = i - 1;
        while (j >= 0 && reqs[order[j]].seq > reqs[key].seq) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    /* Write dirty lines back to device memory in ascending line number. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid)
            dirty_slots[nd++] = i;
    }
    for (i = 1; i < nd; i++) {
        int key = dirty_slots[i];

        j = i - 1;
        while (j >= 0 &&
               lines[dirty_slots[j]].line_index > lines[key].line_index) {
            dirty_slots[j + 1] = dirty_slots[j];
            j--;
        }
        dirty_slots[j + 1] = key;
    }
    for (i = 0; i < nd; i++) {
        writeback_line(dirty_slots[i]);
        lines[dirty_slots[i]].valid = 0;
    }
    dirty_count = 0;

    /* Complete, in submission order and exactly once each, the callbacks of
     * the requests pending at flush start. A slot is released before its
     * callback runs so a re-entrant cd_submit can reuse it; anything
     * submitted from inside a callback is completed by a later flush. */
    for (i = 0; i < nr; i++) {
        int id = order[i];
        cd_done_fn fn = reqs[id].fn;
        void *arg = reqs[id].arg;

        reqs[id].fn = NULL;
        req_pending[id] = 0;
        fn(id, arg);
    }

    return (long)nd;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (fn == NULL)
        return -1;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!req_pending[i]) {
            reqs[i].fn = fn;
            reqs[i].arg = arg;
            reqs[i].seq = next_seq++;
            req_pending[i] = 1;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    if (!device_present())
        return 0;
    return dirty_count;
}

int cd_pending_requests(void)
{
    int i;
    int n = 0;

    if (!device_present())
        return 0;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_pending[i])
            n++;
    }
    return n;
}
