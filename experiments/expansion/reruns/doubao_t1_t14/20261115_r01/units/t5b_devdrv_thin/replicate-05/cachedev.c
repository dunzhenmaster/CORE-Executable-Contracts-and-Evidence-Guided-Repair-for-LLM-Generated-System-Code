#include "cachedev.h"

#include <stdint.h>
#include <string.h>

#define CD_NREGS 4

/*
 * One cache line. A line is allocated only for a device block the driver has
 * written to. dirty_bits records, byte by byte, which positions hold a value
 * written by the driver and not yet flushed: every other byte is read straight
 * from device memory so concurrent DMA changes stay visible.
 */
struct cd_line {
    int used;
    unsigned long tag;                       /* device line index             */
    uint64_t dirty_bits;                     /* bitmap of driver-written bytes */
    unsigned char data[CD_LINE_BYTES];
};

struct cd_req {
    int used;
    int id;                                  /* monotonic submission id       */
    cd_done_fn fn;
    void *arg;
};

static unsigned char *cd_dev;
static size_t cd_dev_size;
static struct cd_line cd_lines[CD_MAX_LINES];
static struct cd_req cd_reqs[CD_MAX_REQUESTS];
static uint32_t cd_regs[CD_NREGS];
static int cd_next_id;

static struct cd_line *cd_find_line(unsigned long tag)
{
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].used && cd_lines[i].tag == tag)
            return &cd_lines[i];
    }
    return NULL;
}

static int cd_range_ok(unsigned long off, unsigned long len)
{
    return cd_dev != NULL && off <= cd_dev_size && len <= cd_dev_size - off;
}

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd_dev = dev_mem;
    cd_dev_size = dev_size;
    memset(cd_lines, 0, sizeof(cd_lines));
    memset(cd_reqs, 0, sizeof(cd_reqs));
    memset(cd_regs, 0, sizeof(cd_regs));
    cd_next_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EINVAL;

    unsigned char *out = (unsigned char *)dst;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long tag = addr / CD_LINE_BYTES;
        unsigned b = (unsigned)(addr % CD_LINE_BYTES);
        struct cd_line *l = cd_find_line(tag);

        if (l != NULL && (l->dirty_bits & (UINT64_C(1) << b)))
            out[i] = l->data[b];                /* driver's unflushed write  */
        else
            out[i] = cd_dev[addr];              /* live device (DMA) content */
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    if (!cd_range_ok(off, len))
        return -CD_EFAULT;
    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EINVAL;

    unsigned long first_tag = off / CD_LINE_BYTES;
    unsigned long last_tag = (off + len - 1) / CD_LINE_BYTES;

    /* Pre-flight: the whole range must be cacheable, otherwise the call must
     * leave the cache untouched (-CD_ENOSPC). */
    int free_slots = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!cd_lines[i].used)
            free_slots++;
    }
    int needed = 0;
    for (unsigned long tag = first_tag; tag <= last_tag; tag++) {
        if (cd_find_line(tag) == NULL)
            needed++;
    }
    if (needed > free_slots)
        return -CD_ENOSPC;

    const unsigned char *in = (const unsigned char *)src;

    for (unsigned long i = 0; i < len; i++) {
        unsigned long addr = off + i;
        unsigned long tag = addr / CD_LINE_BYTES;
        unsigned b = (unsigned)(addr % CD_LINE_BYTES);
        struct cd_line *l = cd_find_line(tag);

        if (l == NULL) {
            for (int j = 0; j < CD_MAX_LINES; j++) {
                if (!cd_lines[j].used) {
                    l = &cd_lines[j];
                    l->used = 1;
                    l->tag = tag;
                    l->dirty_bits = 0;
                    break;
                }
            }
        }

        l->data[b] = in[i];
        l->dirty_bits |= UINT64_C(1) << b;
    }
    return (long)len;
}

long cd_flush(void)
{
    if (cd_dev == NULL)
        return -CD_EFAULT;

    long written = 0;

    /* Write back only the bytes the driver actually wrote, so DMA updates to
     * the other bytes of a cached line are not clobbered. */
    for (int i = 0; i < CD_MAX_LINES; i++) {
        struct cd_line *l = &cd_lines[i];
        uint64_t bits;

        if (!l->used || l->dirty_bits == 0)
            continue;

        bits = l->dirty_bits;
        while (bits != 0) {
            int b = __builtin_ctzll(bits);
            cd_dev[l->tag * CD_LINE_BYTES + (unsigned long)b] = l->data[b];
            bits &= bits - 1;
        }
        written++;

        /* The line now mirrors device memory; release the slot so later
         * writes can use it and reads observe subsequent DMA changes. */
        l->used = 0;
        l->dirty_bits = 0;
    }

    /* Snapshot the requests pending at flush start, in submission order.
     * Requests submitted from inside a callback are not in this snapshot and
     * are therefore left for a later flush. */
    int slots[CD_MAX_REQUESTS];
    int n = 0;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            slots[n++] = i;
    }
    for (int i = 1; i < n; i++) {
        int key = slots[i];
        int j = i - 1;
        while (j >= 0 && cd_reqs[slots[j]].id > cd_reqs[key].id) {
            slots[j + 1] = slots[j];
            j--;
        }
        slots[j + 1] = key;
    }

    for (int i = 0; i < n; i++) {
        int s = slots[i];
        int id = cd_reqs[s].id;
        cd_done_fn fn = cd_reqs[s].fn;
        void *arg = cd_reqs[s].arg;

        cd_reqs[s].used = 0;   /* free before the callback: re-entrant submit */
        fn(id, arg);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    cd_regs[reg] = (uint32_t)(value & 0xFFFFFFFFUL);
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= CD_NREGS)
        return -CD_EINVAL;
    return (long)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    if (fn == NULL)
        return -1;

    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used) {
            cd_reqs[i].used = 1;
            cd_reqs[i].id = cd_next_id++;
            cd_reqs[i].fn = fn;
            cd_reqs[i].arg = arg;
            return cd_reqs[i].id;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].used && cd_lines[i].dirty_bits != 0)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            n++;
    }
    return n;
}
