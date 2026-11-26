#include "cachedev.h"

#include <stdint.h>
#include <string.h>

#define CD_NREGS 4

/* A cached line: valid == 1 means the line at line_no is dirty and its
 * authoritative bytes live in data[]. Invalid slots are free. */
struct cd_line {
    int valid;
    unsigned long line_no;
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int used;
    int id;
    cd_done_fn fn;
    void *arg;
};

/* All layer state lives in this static structure: fixed tables only,
 * no dynamic allocation, no threads. */
static struct {
    unsigned char *mem;
    size_t size;
    int initialized;
    int next_id;
    struct cd_line lines[CD_MAX_LINES];
    struct cd_req reqs[CD_MAX_REQUESTS];
    uint32_t regs[CD_NREGS];
} cd;

static struct cd_line *cd_find_line(unsigned long line_no)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd.lines[i].valid && cd.lines[i].line_no == line_no)
            return &cd.lines[i];
    }
    return NULL;
}

static struct cd_line *cd_alloc_line(void)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd.lines[i].valid)
            return &cd.lines[i];
    }
    return NULL;
}

/* Number of device bytes in a line: a full 64 unless the device ends
 * part-way through the line. */
static size_t cd_line_bytes(unsigned long line_no)
{
    unsigned long start = line_no * CD_LINE_BYTES;
    size_t rest = cd.size - start; /* start < cd.size by construction */

    return rest < CD_LINE_BYTES ? rest : CD_LINE_BYTES;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd.mem = dev_mem;
    cd.size = dev_size;
    cd.initialized = 1;
    cd.next_id = 0;

    for (int i = 0; i < CD_MAX_LINES; i++)
        cd.lines[i].valid = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++)
        cd.reqs[i].used = 0;
    for (int i = 0; i < CD_NREGS; i++)
        cd.regs[i] = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    if (!cd.initialized)
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (off > cd.size || len > cd.size - off)
        return -CD_EFAULT;

    unsigned char *out = dst;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        struct cd_line *l = cd_find_line(pos / CD_LINE_BYTES);

        /* Dirty lines are served entirely from the cache, even for bytes
         * the device has since changed via DMA; other bytes pass through. */
        out[i] = l ? l->data[pos % CD_LINE_BYTES] : cd.mem[pos];
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    if (!cd.initialized)
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (off > cd.size || len > cd.size - off)
        return -CD_EFAULT;
    if (len == 0)
        return 0;

    unsigned long first_line = off / CD_LINE_BYTES;
    unsigned long last_line = (off + len - 1) / CD_LINE_BYTES;

    /* Validate capacity before touching anything: a write that cannot be
     * cached must fail with -CD_ENOSPC and leave the cache unchanged. */
    int needed = 0;
    for (unsigned long ln = first_line; ln <= last_line; ln++) {
        if (cd_find_line(ln) == NULL)
            needed++;
    }

    int free_slots = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd.lines[i].valid)
            free_slots++;
    }
    if (needed > free_slots)
        return -CD_ENOSPC;

    const unsigned char *in = src;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long line_no = pos / CD_LINE_BYTES;
        struct cd_line *l = cd_find_line(line_no);

        if (l == NULL) {
            /* First write to this line: take a whole-line snapshot of the
             * device's current bytes so the other bytes are preserved. */
            l = cd_alloc_line();
            l->valid = 1;
            l->line_no = line_no;
            memcpy(l->data, cd.mem + line_no * CD_LINE_BYTES,
                   cd_line_bytes(line_no));
        }

        l->data[pos % CD_LINE_BYTES] = in[i];
    }

    return (long)len;
}

long cd_flush(void)
{
    if (!cd.initialized)
        return -CD_EFAULT;

    /* Detach every request pending at flush entry into a stack snapshot and
     * free its table slots first, so a callback may re-enter cd_submit()/
     * cd_write()/cd_flush(); requests submitted from a callback land in the
     * live table and wait for a later flush. */
    struct cd_req snap[CD_MAX_REQUESTS];
    int pending = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd.reqs[i].used) {
            snap[pending++] = cd.reqs[i];
            cd.reqs[i].used = 0;
        }
    }

    long flushed = 0;

    /* Push all dirty lines back to device memory before any callback runs. */
    for (int i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *l = &cd.lines[i];

        if (!l->valid)
            continue;

        memcpy(cd.mem + l->line_no * CD_LINE_BYTES, l->data,
               cd_line_bytes(l->line_no));
        l->valid = 0;
        flushed++;
    }

    for (int i = 0; i < pending; i++) {
        if (snap[i].fn != NULL)
            snap[i].fn(snap[i].id, snap[i].arg);
    }

    return flushed;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd.initialized)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    /* Registers are 32 bits wide: reject an unrepresentable value instead
     * of letting the hardware silently truncate it. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;

    cd.regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd.initialized)
        return -CD_EFAULT;
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;

    return (long)cd.regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (!cd.initialized)
        return -1;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd.reqs[i].used) {
            cd.reqs[i].used = 1;
            cd.reqs[i].fn = fn;
            cd.reqs[i].arg = arg;
            cd.reqs[i].id = cd.next_id++;
            return cd.reqs[i].id;
        }
    }

    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd.lines[i].valid)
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
