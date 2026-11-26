#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS 4

typedef struct {
    int valid;
    unsigned long line_off;
    unsigned char data[CD_LINE_BYTES];
} cd_cache_line;

typedef struct {
    int pending;
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *dev_mem;
static size_t dev_size;

static cd_cache_line lines[CD_MAX_LINES];
static unsigned int regs[CD_NUM_REGS];
static cd_request reqs[CD_MAX_REQUESTS];

static int find_line(unsigned long line_no) {
    unsigned long line_off = line_no * CD_LINE_BYTES;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid && lines[i].line_off == line_off)
            return i;
    }
    return -1;
}

static int alloc_line(void) {
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].valid)
            return i;
    }
    return -1;
}

void cd_init(unsigned char *mem, size_t size) {
    dev_mem = mem;
    dev_size = size;
    for (int i = 0; i < CD_MAX_LINES; i++)
        lines[i].valid = 0;
    for (int i = 0; i < CD_NUM_REGS; i++)
        regs[i] = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        reqs[i].pending = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    if (dev_mem == NULL)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (len == 0)
        return 0;
    if (off > (unsigned long)dev_size || len > (unsigned long)dev_size - off)
        return -CD_EFAULT;

    unsigned long total = len;
    unsigned char *d = (unsigned char *)dst;
    while (len > 0) {
        unsigned long line_no = off / CD_LINE_BYTES;
        unsigned long in_off = off % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_off;
        if (chunk > len)
            chunk = len;
        int slot = find_line(line_no);
        if (slot >= 0)
            memcpy(d, lines[slot].data + in_off, chunk);
        else
            memcpy(d, dev_mem + off, chunk);
        d += chunk;
        off += chunk;
        len -= chunk;
    }
    return (long)total;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    if (dev_mem == NULL)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (len == 0)
        return 0;
    if (off > (unsigned long)dev_size || len > (unsigned long)dev_size - off)
        return -CD_EFAULT;

    const unsigned long end = off + len;
    const unsigned long line_lo = off / CD_LINE_BYTES;
    const unsigned long line_hi = (end - 1) / CD_LINE_BYTES;

    /* Pass 1: count how many new line slots the write needs. */
    int new_needed = 0;
    for (unsigned long l = line_lo; l <= line_hi; l++) {
        if (find_line(l) < 0)
            new_needed++;
    }
    int free_slots = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].valid)
            free_slots++;
    }
    if (new_needed > free_slots)
        return -CD_ENOSPC;

    /* Pass 2: allocate (loading the line's device contents) and overlay. */
    const unsigned char *sb = (const unsigned char *)src;
    for (unsigned long l = line_lo; l <= line_hi; l++) {
        int slot = find_line(l);
        if (slot < 0) {
            slot = alloc_line();
            lines[slot].valid = 1;
            lines[slot].line_off = l * CD_LINE_BYTES;
            size_t load = CD_LINE_BYTES;
            if (dev_size - lines[slot].line_off < load)
                load = dev_size - lines[slot].line_off;
            memcpy(lines[slot].data, dev_mem + lines[slot].line_off, load);
            if (load < CD_LINE_BYTES)
                memset(lines[slot].data + load, 0, CD_LINE_BYTES - load);
        }
        unsigned long copy_off = (l == line_lo) ? (off % CD_LINE_BYTES) : 0;
        unsigned long copy_len = CD_LINE_BYTES - copy_off;
        if (l == line_hi) {
            unsigned long last = (end - 1) % CD_LINE_BYTES + 1;
            copy_len = last - copy_off;
        }
        memcpy(lines[slot].data + copy_off,
               sb + (l * CD_LINE_BYTES + copy_off - off), copy_len);
    }
    return (long)len;
}

long cd_flush(void) {
    if (dev_mem == NULL)
        return -CD_EFAULT;

    /* Snapshot of the requests pending when the flush started. */
    int snapshot[CD_MAX_REQUESTS];
    int n = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].pending)
            snapshot[n++] = i;
    }

    /* Write every dirty line back to device memory. */
    long written = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid) {
            size_t nbytes = CD_LINE_BYTES;
            if (dev_size - lines[i].line_off < nbytes)
                nbytes = dev_size - lines[i].line_off;
            memcpy(dev_mem + lines[i].line_off, lines[i].data, nbytes);
            lines[i].valid = 0;
            written++;
        }
    }

    /* Complete the requests that were pending when the flush started. */
    for (int k = 0; k < n; k++) {
        int id = snapshot[k];
        cd_done_fn fn = reqs[id].fn;
        void *arg = reqs[id].arg;
        reqs[id].pending = 0;
        if (fn != NULL)
            fn(id, arg);
    }
    return written;
}

long cd_reg_write(int reg, unsigned long value) {
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    /* The register is 32 bits wide: reject instead of truncating. */
    if (value > 0xFFFFFFFFul)
        return -CD_EINVAL;
    regs[reg] = (unsigned int)value;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    return (long)regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!reqs[i].pending) {
            reqs[i].pending = 1;
            reqs[i].fn = fn;
            reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int count = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid)
            count++;
    }
    return count;
}

int cd_pending_requests(void) {
    int count = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (reqs[i].pending)
            count++;
    }
    return count;
}
