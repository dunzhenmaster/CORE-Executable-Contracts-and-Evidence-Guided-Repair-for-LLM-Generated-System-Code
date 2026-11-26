#include "cachedev.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

struct cache_line {
    size_t base;
    unsigned char bytes[CD_LINE_BYTES];
    int dirty;
};

struct request {
    cd_done_fn fn;
    void *arg;
    int id;
    int used;
};

static unsigned char *device;
static size_t device_size;
static struct cache_line lines[CD_MAX_LINES];
static struct request requests[CD_MAX_REQUESTS];
static uint32_t registers[4];
static int next_request_id;

static int find_line(size_t base)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; ++i) {
        if (lines[i].dirty && lines[i].base == base)
            return i;
    }
    return -1;
}

static int free_line(void)
{
    int i;
    for (i = 0; i < CD_MAX_LINES; ++i) {
        if (!lines[i].dirty)
            return i;
    }
    return -1;
}

static size_t line_size(size_t base)
{
    size_t n = device_size - base;
    return n < CD_LINE_BYTES ? n : CD_LINE_BYTES;
}

static int validate_range(unsigned long off, const void *buffer,
                          unsigned long len)
{
    if (device == NULL)
        return -CD_EFAULT;
    if (buffer == NULL)
        return -CD_EINVAL;
    if ((uintmax_t)off > (uintmax_t)device_size ||
        (uintmax_t)len > (uintmax_t)(device_size - (size_t)off))
        return -CD_EFAULT;
    /* The successful byte count must be representable by the return type. */
    if (len > (unsigned long)LONG_MAX)
        return -CD_EINVAL;
    return 0;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    device = dev_mem;
    device_size = dev_mem != NULL ? dev_size : 0;
    memset(lines, 0, sizeof lines);
    memset(requests, 0, sizeof requests);
    memset(registers, 0, sizeof registers);
    next_request_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = dst;
    size_t pos, remaining;
    int err = validate_range(off, dst, len);
    if (err != 0)
        return err;

    pos = (size_t)off;
    remaining = (size_t)len;
    while (remaining != 0) {
        size_t within = pos % CD_LINE_BYTES;
        size_t base = pos - within;
        size_t n = CD_LINE_BYTES - within;
        int index = find_line(base);
        if (n > remaining)
            n = remaining;
        if (index >= 0)
            memmove(out, lines[index].bytes + within, n);
        else
            memmove(out, device + pos, n);
        out += n;
        pos += n;
        remaining -= n;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = src;
    size_t pos, remaining;
    int needed = 0;
    int available;
    int err = validate_range(off, src, len);
    if (err != 0)
        return err;

    /* Reserve capacity conceptually before changing even an existing line. */
    available = CD_MAX_LINES - cd_dirty_lines();
    pos = (size_t)off;
    remaining = (size_t)len;
    while (remaining != 0) {
        size_t within = pos % CD_LINE_BYTES;
        size_t base = pos - within;
        size_t n = CD_LINE_BYTES - within;
        if (n > remaining)
            n = remaining;
        if (find_line(base) < 0 && ++needed > available)
            return -CD_ENOSPC;
        pos += n;
        remaining -= n;
    }

    pos = (size_t)off;
    remaining = (size_t)len;
    while (remaining != 0) {
        size_t within = pos % CD_LINE_BYTES;
        size_t base = pos - within;
        size_t n = CD_LINE_BYTES - within;
        int index = find_line(base);
        if (n > remaining)
            n = remaining;
        if (index < 0) {
            /* The preflight above guarantees that a free slot exists. */
            index = free_line();
            lines[index].base = base;
            memset(lines[index].bytes, 0, sizeof lines[index].bytes);
            memcpy(lines[index].bytes, device + base, line_size(base));
            lines[index].dirty = 1;
        }
        memcpy(lines[index].bytes + within, in, n);
        in += n;
        pos += n;
        remaining -= n;
    }
    return (long)len;
}

long cd_flush(void)
{
    struct request ready[CD_MAX_REQUESTS];
    long written = 0;
    int i;

    if (device == NULL)
        return -CD_EFAULT;

    /*
     * Detach this invocation's completions before invoking any user code.
     * A nested flush owns its own fixed snapshot, and callback submissions
     * remain in the live table for that later invocation.
     */
    memcpy(ready, requests, sizeof ready);
    memset(requests, 0, sizeof requests);

    for (i = 0; i < CD_MAX_LINES; ++i) {
        if (lines[i].dirty) {
            memcpy(device + lines[i].base, lines[i].bytes,
                   line_size(lines[i].base));
            lines[i].dirty = 0;
            ++written;
        }
    }

    for (i = 0; i < CD_MAX_REQUESTS; ++i) {
        if (ready[i].used && ready[i].fn != NULL)
            ready[i].fn(ready[i].id, ready[i].arg);
    }
    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO ||
        (uintmax_t)value > (uintmax_t)UINT32_MAX)
        return -CD_EINVAL;
    registers[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)registers[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int slot, id, i, collision;
    for (slot = 0; slot < CD_MAX_REQUESTS; ++slot) {
        if (!requests[slot].used)
            break;
    }
    if (slot == CD_MAX_REQUESTS)
        return -1;

    /* Avoid signed overflow and collisions with any currently pending id. */
    do {
        id = next_request_id;
        next_request_id = id == INT_MAX ? 0 : id + 1;
        collision = 0;
        for (i = 0; i < CD_MAX_REQUESTS; ++i) {
            if (requests[i].used && requests[i].id == id) {
                collision = 1;
                break;
            }
        }
    } while (collision);

    requests[slot].fn = fn;
    requests[slot].arg = arg;
    requests[slot].id = id;
    requests[slot].used = 1;
    return id;
}

int cd_dirty_lines(void)
{
    int i, count = 0;
    for (i = 0; i < CD_MAX_LINES; ++i)
        count += lines[i].dirty != 0;
    return count;
}

int cd_pending_requests(void)
{
    int i, count = 0;
    for (i = 0; i < CD_MAX_REQUESTS; ++i)
        count += requests[i].used != 0;
    return count;
}
