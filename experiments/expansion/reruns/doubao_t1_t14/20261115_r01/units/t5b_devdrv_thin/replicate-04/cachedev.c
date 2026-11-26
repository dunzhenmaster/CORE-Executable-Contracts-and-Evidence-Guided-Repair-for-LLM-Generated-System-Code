#include "cachedev.h"

#include <stdint.h>

/*
 * Write-back block cache in front of caller-owned device memory.
 *
 * The device may change its own memory at any time (DMA), so the cache only
 * shadows bytes the driver has written: each line carries a 64-bit mask saying
 * which of its 64 bytes hold a driver value. Reads of unmasked bytes go straight
 * to live device memory, and flush writes back only the masked bytes.
 */

#define CD_REG_COUNT 4

struct cd_line {
    long tag;                       /* device line index (off / 64), -1 = free */
    uint64_t mask;                  /* bit j set: data[j] is a written byte     */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_request {
    cd_done_fn fn;
    void *arg;
    int id;
    int used;
};

static unsigned char *cd_mem;
static size_t cd_size;
static int cd_ready;

static struct cd_line cd_lines[CD_MAX_LINES];

static uint32_t cd_regs[CD_REG_COUNT];

static struct cd_request cd_reqs[CD_MAX_REQUESTS];
static int cd_req_head;
static int cd_req_tail;
static int cd_req_count;
static int cd_next_id;

static int cd_find_line(long tag)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag == tag)
            return i;
    }
    return -1;
}

static int cd_alloc_line(void)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag < 0)
            return i;
    }
    return -1;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd_mem = dev_mem;
    cd_size = dev_size;
    cd_ready = 1;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        cd_lines[i].tag = -1;
        cd_lines[i].mask = 0;
    }

    for (int i = 0; i < CD_REG_COUNT; i++)
        cd_regs[i] = 0;

    cd_req_head = 0;
    cd_req_tail = 0;
    cd_req_count = 0;
    cd_next_id = 0;
}

/* Returns 1 when [off, off+len) lies inside the registered device. */
static int cd_range_ok(unsigned long off, unsigned long len)
{
    if (!cd_ready)
        return 0;
    if (off > cd_size || len > cd_size - off)
        return 0;
    return 1;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out;

    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (dst == NULL)
        return -CD_EINVAL;
    if (len == 0)
        return 0;

    out = dst;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        long tag = (long)(addr / CD_LINE_BYTES);
        int bit = (int)(addr % CD_LINE_BYTES);
        int slot = cd_find_line(tag);

        if (slot >= 0 && (cd_lines[slot].mask & (1ULL << bit)))
            out[i] = cd_lines[slot].data[bit];   /* driver's pending write */
        else
            out[i] = cd_mem[addr];               /* live device byte (DMA-safe) */
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in;
    unsigned long first_line;
    unsigned long last_line;
    int needed = 0;
    int free_slots = 0;

    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (src == NULL)
        return -CD_EINVAL;
    if (len == 0)
        return 0;

    first_line = off / CD_LINE_BYTES;
    last_line = (off + len - 1) / CD_LINE_BYTES;

    /*
     * Reserve everything before mutating: if the range needs more distinct
     * lines than the table can hold, fail with -CD_ENOSPC and leave the
     * cache exactly as it was.
     */
    for (unsigned long t = first_line; t <= last_line; t++) {
        if (cd_find_line((long)t) < 0)
            needed++;
    }
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag < 0)
            free_slots++;
    }
    if (needed > free_slots)
        return -CD_ENOSPC;

    in = src;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        long tag = (long)(addr / CD_LINE_BYTES);
        int bit = (int)(addr % CD_LINE_BYTES);
        int slot = cd_find_line(tag);

        if (slot < 0) {
            slot = cd_alloc_line();
            cd_lines[slot].tag = tag;
            cd_lines[slot].mask = 0;
        }
        cd_lines[slot].data[bit] = in[i];
        cd_lines[slot].mask |= (1ULL << bit);
    }
    return (long)len;
}

long cd_flush(void)
{
    int written;

    if (!cd_ready)
        return -CD_EFAULT;

    /* Write back only the bytes the driver actually touched, one line per slot. */
    written = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *line = &cd_lines[i];

        if (line->tag < 0 || line->mask == 0)
            continue;

        {
            unsigned long base =
                (unsigned long)line->tag * CD_LINE_BYTES;
            uint64_t mask = line->mask;

            for (int bit = 0; bit < CD_LINE_BYTES; bit++) {
                if (mask & (1ULL << bit))
                    cd_mem[base + (unsigned long)bit] = line->data[bit];
            }
        }
        written++;
        line->tag = -1;
        line->mask = 0;
    }

    /*
     * Complete exactly the requests pending when the flush started, once each,
     * in submission order. Entries are removed before their callback runs, so a
     * request submitted by a callback stays for a later flush; the count guard
     * also makes a re-entrant cd_flush() from a callback safe.
     */
    int pending = cd_req_count;
    for (int k = 0; k < pending; k++) {
        int idx;
        cd_done_fn fn;
        void *arg;
        int id;

        if (cd_req_count == 0)
            break;

        idx = cd_req_head;
        fn = cd_reqs[idx].fn;
        arg = cd_reqs[idx].arg;
        id = cd_reqs[idx].id;

        cd_reqs[idx].used = 0;
        cd_reqs[idx].fn = 0;
        cd_req_head = (cd_req_head + 1) % CD_MAX_REQUESTS;
        cd_req_count--;

        if (fn != 0)
            fn(id, arg);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;

    /* Registers are 32 bits wide: the hardware keeps only the low 32 bits. */
    cd_regs[reg] = (uint32_t)(value & 0xFFFFFFFFUL);
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    return (long)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int idx;

    if (fn == 0 || cd_req_count >= CD_MAX_REQUESTS)
        return -1;

    idx = cd_req_tail;
    cd_reqs[idx].fn = fn;
    cd_reqs[idx].arg = arg;
    cd_reqs[idx].id = cd_next_id++;
    cd_reqs[idx].used = 1;

    cd_req_tail = (cd_req_tail + 1) % CD_MAX_REQUESTS;
    cd_req_count++;

    return cd_reqs[idx].id;
}

int cd_dirty_lines(void)
{
    int n = 0;

    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag >= 0 && cd_lines[i].mask != 0)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    return cd_req_count;
}
