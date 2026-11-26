#include <string.h>
#include <stdint.h>

#include "cachedev.h"

/*
 * Fixed, statically owned state. No allocation, threads or I/O.
 *
 * A cache slot is in use exactly while its line is dirty. A slot holds the
 * whole 64-byte line image so that partial-line writes leave the other bytes
 * untouched and cd_read can serve every byte of a dirty line from the cache.
 */
struct cd_line {
    int used;
    unsigned long index;             /* line number: device offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int used;
    int id;
    cd_done_fn fn;
    void *arg;
};

static struct {
    unsigned char *mem;
    size_t size;
    int registered;
    int next_id;
    struct cd_line lines[CD_MAX_LINES];
    struct cd_req reqs[CD_MAX_REQUESTS];
    uint32_t regs[4];
} cd;

/* ---- internal helpers ---------------------------------------------------- */

static int cd_find_line(unsigned long index)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd.lines[i].used && cd.lines[i].index == index)
            return i;
    }
    return -1;
}

static int cd_range_ok(unsigned long off, unsigned long len)
{
    /* True iff [off, off + len) lies inside the registered device. */
    return off <= cd.size && len <= cd.size - off;
}

/* Number of device bytes of a line that actually lie inside the region. */
static unsigned long cd_line_device_bytes(unsigned long index)
{
    unsigned long start = index * CD_LINE_BYTES;
    unsigned long end = start + CD_LINE_BYTES;

    if (end <= cd.size)
        return CD_LINE_BYTES;
    if (start >= cd.size)
        return 0;
    return cd.size - start;
}

/* Bring a not-yet-cached line into a free slot, seeded from device memory. */
static int cd_install_line(unsigned long index)
{
    int slot = -1;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd.lines[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -1;

    memset(&cd.lines[slot], 0, sizeof cd.lines[slot]);
    cd.lines[slot].used = 1;
    cd.lines[slot].index = index;

    unsigned long n = cd_line_device_bytes(index);
    if (n)
        memcpy(cd.lines[slot].data, cd.mem + index * CD_LINE_BYTES, n);
    return slot;
}

/* ---- public API ---------------------------------------------------------- */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    memset(&cd, 0, sizeof cd);
    cd.mem = dev_mem;
    cd.size = dev_size;
    cd.registered = (dev_mem != 0);
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    if (!cd.registered)
        return -CD_EFAULT;
    if (dst == 0)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    unsigned char *out = dst;
    unsigned long pos = off;
    unsigned long end = off + len;

    while (pos < end) {
        unsigned long index = pos / CD_LINE_BYTES;
        unsigned long line_start = index * CD_LINE_BYTES;
        unsigned long seg_end = line_start + CD_LINE_BYTES;
        unsigned long chunk;
        int slot;

        if (seg_end > end)
            seg_end = end;
        chunk = seg_end - pos;

        slot = cd_find_line(index);
        if (slot >= 0) {
            /* Dirty line: the cached image wins for every byte. */
            memcpy(out + (pos - off),
                   cd.lines[slot].data + (pos - line_start), chunk);
        } else {
            /* Clean line: observe the device's current bytes (DMA included). */
            memcpy(out + (pos - off), cd.mem + pos, chunk);
        }
        pos = seg_end;
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    if (!cd.registered)
        return -CD_EFAULT;
    if (src == 0)
        return -CD_EINVAL;
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    unsigned long end = off + len;
    unsigned long first = off / CD_LINE_BYTES;
    unsigned long last = (end - 1) / CD_LINE_BYTES;

    /*
     * Capacity pre-check: every touched line must either already be cached or
     * fit in a free slot. Count first so an ENOSPC failure changes nothing.
     */
    int free_slots = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd.lines[i].used)
            free_slots++;
    }
    for (unsigned long index = first; index <= last; index++) {
        if (cd_find_line(index) < 0) {
            if (free_slots == 0)
                return -CD_ENOSPC;
            free_slots--;
        }
    }

    const unsigned char *in = src;
    unsigned long pos = off;

    while (pos < end) {
        unsigned long index = pos / CD_LINE_BYTES;
        unsigned long line_start = index * CD_LINE_BYTES;
        unsigned long seg_end = line_start + CD_LINE_BYTES;
        unsigned long chunk;
        int slot;

        if (seg_end > end)
            seg_end = end;
        chunk = seg_end - pos;

        slot = cd_find_line(index);
        if (slot < 0)
            slot = cd_install_line(index); /* pre-check guarantees a slot */

        memcpy(cd.lines[slot].data + (pos - line_start),
               in + (pos - off), chunk);
        pos = seg_end;
    }

    return (long)len;
}

long cd_flush(void)
{
    if (!cd.registered)
        return -CD_EFAULT;

    long written = 0;

    /* Write every dirty line back to device memory first. */
    for (int i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *line = &cd.lines[i];

        if (!line->used)
            continue;

        unsigned long n = cd_line_device_bytes(line->index);
        if (n)
            memcpy(cd.mem + line->index * CD_LINE_BYTES, line->data, n);
        written++;
        line->used = 0;
    }

    /*
     * Snapshot the requests pending at flush start, release their slots, then
     * fire the callbacks. Releasing first means a callback's cd_submit() can
     * reuse a slot; such a request is not in the snapshot and therefore waits
     * for a later flush.
     */
    struct cd_req snapshot[CD_MAX_REQUESTS];
    int n = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd.reqs[i].used) {
            snapshot[n++] = cd.reqs[i];
            cd.reqs[i].used = 0;
        }
    }

    for (int k = 0; k < n; k++)
        snapshot[k].fn(snapshot[k].id, snapshot[k].arg);

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    /* Refuse what a 32-bit register cannot hold rather than truncating. */
    if (value > UINT32_MAX)
        return -CD_EINVAL;

    cd.regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO)
        return -CD_EINVAL;
    return (long)cd.regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (fn == 0)
        return -1;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd.reqs[i].used) {
            cd.reqs[i].used = 1;
            cd.reqs[i].id = cd.next_id++;
            cd.reqs[i].fn = fn;
            cd.reqs[i].arg = arg;
            return cd.reqs[i].id;
        }
    }
    return -1; /* request table full */
}

int cd_dirty_lines(void)
{
    int n = 0;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd.lines[i].used)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd.reqs[i].used)
            n++;
    }
    return n;
}
