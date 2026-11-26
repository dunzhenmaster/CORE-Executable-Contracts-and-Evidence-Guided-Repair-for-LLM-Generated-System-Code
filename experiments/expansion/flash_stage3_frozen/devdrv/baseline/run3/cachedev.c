#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS      4
#define CD_REG_VALUE_MAX 0xFFFFFFFFUL

typedef struct {
    int valid;
    unsigned long line;                 /* line index inside the device */
    unsigned char data[CD_LINE_BYTES];  /* whole-line snapshot, modified by writes */
} cd_line_t;

typedef struct {
    int used;
    unsigned long gen;                  /* identifies this submit across re-entry */
    cd_done_fn fn;
    void *arg;
} cd_req_t;

static struct {
    unsigned char *mem;
    size_t size;
    int registered;
    cd_line_t lines[CD_MAX_LINES];
    unsigned long regs[CD_NUM_REGS];
    cd_req_t reqs[CD_MAX_REQUESTS];
    unsigned long gen_next;
} cd_state;

/* Number of bytes the device actually holds for a cache line (the last line of
 * a device whose size is not a multiple of CD_LINE_BYTES is short). */
static size_t line_len(unsigned long line)
{
    unsigned long start = line * (unsigned long)CD_LINE_BYTES;
    size_t avail;

    if (start >= (unsigned long)cd_state.size)
        return 0;
    avail = cd_state.size - (size_t)start;
    return avail < (size_t)CD_LINE_BYTES ? avail : (size_t)CD_LINE_BYTES;
}

static int line_find(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (cd_state.lines[i].valid && cd_state.lines[i].line == line)
            return i;
    return -1;
}

static int line_alloc(unsigned long line)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!cd_state.lines[i].valid) {
            size_t n = line_len(line);

            cd_state.lines[i].valid = 1;
            cd_state.lines[i].line = line;
            memset(cd_state.lines[i].data, 0, sizeof cd_state.lines[i].data);
            if (n > 0)
                memcpy(cd_state.lines[i].data,
                       cd_state.mem + (size_t)(line * (unsigned long)CD_LINE_BYTES),
                       n);
            return i;
        }
    }
    return -1;
}

static int dirty_count(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_LINES; i++)
        if (cd_state.lines[i].valid)
            n++;
    return n;
}

static int range_ok(unsigned long off, unsigned long len)
{
    if (off > (unsigned long)cd_state.size)
        return 0;
    if (len > (unsigned long)cd_state.size - off)
        return 0;
    return 1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    memset(&cd_state, 0, sizeof cd_state);
    cd_state.mem = dev_mem;
    cd_state.size = dev_size;
    cd_state.registered = (dev_mem != NULL && dev_size > 0) ? 1 : 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long done = 0;

    if (!cd_state.registered)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    while (done < len) {
        unsigned long pos = off + done;
        unsigned long line = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long start = line * (unsigned long)CD_LINE_BYTES;
        unsigned long end = start + (unsigned long)line_len(line);
        unsigned long chunk;
        int slot;

        if (end > off + len)
            end = off + len;
        chunk = end - pos;

        slot = line_find(line);
        if (slot >= 0)
            memcpy(d + done, cd_state.lines[slot].data + (pos - start), chunk);
        else
            memcpy(d + done, cd_state.mem + pos, chunk);
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *s = (const unsigned char *)src;
    unsigned long first, last, line, needed = 0;

    if (!cd_state.registered)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (!range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    first = off / (unsigned long)CD_LINE_BYTES;
    last = (off + len - 1) / (unsigned long)CD_LINE_BYTES;

    /* Count the lines that would have to be brought into the cache. Nothing is
     * modified until the request is known to fit. */
    for (line = first; line <= last; line++)
        if (line_find(line) < 0)
            needed++;
    if (needed > (unsigned long)(CD_MAX_LINES - dirty_count()))
        return -CD_ENOSPC;

    for (line = first; line <= last; line++) {
        unsigned long start = line * (unsigned long)CD_LINE_BYTES;
        unsigned long end = start + (unsigned long)line_len(line);
        unsigned long from = off > start ? off : start;
        unsigned long to = (off + len) < end ? (off + len) : end;
        int slot = line_find(line);

        if (slot < 0)
            slot = line_alloc(line);
        if (to > from)
            memcpy(cd_state.lines[slot].data + (from - start),
                   s + (from - off), to - from);
    }
    return (long)len;
}

long cd_flush(void)
{
    int snap_used[CD_MAX_REQUESTS];
    unsigned long snap_gen[CD_MAX_REQUESTS];
    long written = 0;
    int i;

    if (!cd_state.registered)
        return -CD_EFAULT;

    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long line;
        size_t n;

        if (!cd_state.lines[i].valid)
            continue;
        line = cd_state.lines[i].line;
        n = line_len(line);
        if (n > 0)
            memcpy(cd_state.mem + (size_t)(line * (unsigned long)CD_LINE_BYTES),
                   cd_state.lines[i].data, n);
        cd_state.lines[i].valid = 0;
        written++;
    }

    /* Requests pending when the flush started are completed now, after the
     * writeback. Callbacks run with the slot already released so that they may
     * submit again; the generation guard keeps a re-submitted request from
     * being completed by this flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        snap_used[i] = cd_state.reqs[i].used;
        snap_gen[i] = cd_state.reqs[i].gen;
    }

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        cd_done_fn fn;
        void *arg;

        if (!snap_used[i])
            continue;
        if (!cd_state.reqs[i].used || cd_state.reqs[i].gen != snap_gen[i])
            continue;
        fn = cd_state.reqs[i].fn;
        arg = cd_state.reqs[i].arg;
        cd_state.reqs[i].used = 0;
        cd_state.reqs[i].gen = 0;
        if (fn != NULL)
            fn(i, arg);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_state.registered)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    if (value > CD_REG_VALUE_MAX)
        return -CD_EINVAL;
    cd_state.regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_state.registered)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NUM_REGS)
        return -CD_EINVAL;
    return (long)cd_state.regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (!cd_state.registered)
        return -CD_EFAULT;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_state.reqs[i].used) {
            cd_state.gen_next++;
            cd_state.reqs[i].used = 1;
            cd_state.reqs[i].gen = cd_state.gen_next;
            cd_state.reqs[i].fn = fn;
            cd_state.reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    return dirty_count();
}

int cd_pending_requests(void)
{
    int i, n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++)
        if (cd_state.reqs[i].used)
            n++;
    return n;
}
