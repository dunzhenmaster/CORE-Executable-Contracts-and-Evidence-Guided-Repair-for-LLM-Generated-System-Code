#include "cachedev.h"

#include <string.h>

/* Fixed tables owned by the layer; no allocator, no threads, no signals. */

static unsigned char *s_dev;
static size_t s_dev_size;

struct line {
    int valid;              /* slot holds a cached line */
    int dirty;              /* line is dirty (written, not flushed) */
    unsigned long tag;      /* line index = offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
};

static struct line s_cache[CD_MAX_LINES];

struct request {
    int used;
    int pending;
    cd_done_fn fn;
    void *arg;
};

static struct request s_req[CD_MAX_REQUESTS];

static unsigned long s_regs[CD_REG_BLKNO + 1];

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    s_dev = dev_mem;
    s_dev_size = dev_size;
    for (i = 0; i < CD_MAX_LINES; i++) {
        s_cache[i].valid = 0;
        s_cache[i].dirty = 0;
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        s_req[i].used = 0;
        s_req[i].pending = 0;
    }
    for (i = 0; i <= CD_REG_BLKNO; i++)
        s_regs[i] = 0;
}

/* 1 if [off, off+len) lies entirely inside the registered device. */
static int range_ok(unsigned long off, unsigned long len)
{
    if (s_dev == NULL)
        return 0;
    if (off > (unsigned long)s_dev_size)
        return 0;
    if (len > (unsigned long)s_dev_size - off)
        return 0;
    return 1;
}

static int find_line(unsigned long tag)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (s_cache[i].valid && s_cache[i].tag == tag)
            return i;
    return -1;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d;
    unsigned long remaining;

    if (dst == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;

    d = (unsigned char *)dst;
    remaining = len;
    while (remaining > 0) {
        unsigned long line = off / CD_LINE_BYTES;
        unsigned long in_line = off % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int i;

        if (chunk > remaining)
            chunk = remaining;
        i = find_line(line);
        if (i >= 0 && s_cache[i].dirty)
            memcpy(d, s_cache[i].data + in_line, chunk);
        else
            memcpy(d, s_dev + off, chunk);
        d += chunk;
        off += chunk;
        remaining -= chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s;
    unsigned long remaining;
    unsigned long start;

    if (src == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;

    /* Pass 1: make sure every touched line is cached or a slot is free,
     * so an uncacheable write leaves the cache unchanged. */
    start = off;
    remaining = len;
    while (remaining > 0) {
        unsigned long line = start / CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - (start % CD_LINE_BYTES);
        int i;

        if (chunk > remaining)
            chunk = remaining;
        if (find_line(line) < 0) {
            for (i = 0; i < CD_MAX_LINES; i++)
                if (!s_cache[i].valid)
                    break;
            if (i == CD_MAX_LINES)
                return -CD_ENOSPC;
        }
        start += chunk;
        remaining -= chunk;
    }

    /* Pass 2: dirty the lines, preserving the untouched bytes of each
     * partially written line (seed from device memory on first touch). */
    s = (const unsigned char *)src;
    start = off;
    remaining = len;
    while (remaining > 0) {
        unsigned long line = start / CD_LINE_BYTES;
        unsigned long in_line = start % CD_LINE_BYTES;
        unsigned long chunk = CD_LINE_BYTES - in_line;
        int i;

        if (chunk > remaining)
            chunk = remaining;
        i = find_line(line);
        if (i < 0) {
            unsigned long base = line * CD_LINE_BYTES;
            unsigned long avail = (unsigned long)s_dev_size - base;
            unsigned long nbytes = avail < CD_LINE_BYTES ? avail : CD_LINE_BYTES;
            int j;

            for (j = 0; j < CD_MAX_LINES; j++)
                if (!s_cache[j].valid)
                    break;
            memcpy(s_cache[j].data, s_dev + base, nbytes);
            memset(s_cache[j].data + nbytes, 0, CD_LINE_BYTES - nbytes);
            s_cache[j].valid = 1;
            s_cache[j].tag = line;
            s_cache[j].dirty = 0;
            i = j;
        }
        memcpy(s_cache[i].data + in_line, s, chunk);
        s_cache[i].dirty = 1;
        s += chunk;
        start += chunk;
        remaining -= chunk;
    }
    return (long)len;
}

long cd_flush(void)
{
    struct {
        int id;
        cd_done_fn fn;
        void *arg;
    } done[CD_MAX_REQUESTS];
    long n = 0;
    int nd = 0;
    int i, j;

    if (s_dev == NULL)
        return -CD_EFAULT;

    /* Write back dirty lines first; device memory is updated here. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (s_cache[i].valid && s_cache[i].dirty) {
            unsigned long base = s_cache[i].tag * CD_LINE_BYTES;
            unsigned long avail = (unsigned long)s_dev_size - base;
            unsigned long nbytes = avail < CD_LINE_BYTES ? avail : CD_LINE_BYTES;

            memcpy(s_dev + base, s_cache[i].data, nbytes);
            s_cache[i].dirty = 0;
            n++;
        }
    }

    /* Snapshot every request pending at flush start, free their slots,
     * then run the callbacks (they may re-enter the driver). */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (s_req[i].used && s_req[i].pending) {
            done[nd].id = i;
            done[nd].fn = s_req[i].fn;
            done[nd].arg = s_req[i].arg;
            nd++;
            s_req[i].used = 0;
            s_req[i].pending = 0;
        }
    }
    for (j = 0; j < nd; j++)
        if (done[j].fn != NULL)
            done[j].fn(done[j].id, done[j].arg);

    return n;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (s_dev == NULL)
        return -CD_EFAULT;
    if (reg < 0 || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;
    s_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (s_dev == NULL)
        return -CD_EFAULT;
    if (reg < 0 || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)s_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!s_req[i].used) {
            s_req[i].used = 1;
            s_req[i].pending = 1;
            s_req[i].fn = fn;
            s_req[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (s_cache[i].valid && s_cache[i].dirty)
            n++;
    return n;
}

int cd_pending_requests(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (s_req[i].used && s_req[i].pending)
            n++;
    return n;
}
