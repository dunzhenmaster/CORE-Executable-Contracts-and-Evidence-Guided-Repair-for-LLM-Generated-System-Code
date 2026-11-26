#include "cachedev.h"

#include <stddef.h>
#include <string.h>

/*
 * Write-back block cache plus a 32-bit register file and a completion-request
 * table sitting in front of a caller-owned device memory region.
 *
 * All state is static. The cache keeps ONLY dirty lines: a slot is either free
 * or holds one whole 64-byte line that the driver has written and not yet
 * flushed. Device memory is touched only from cd_flush().
 */

typedef struct {
    int valid;                 /* slot holds a dirty line                 */
    unsigned long line_index;  /* device line number (off / CD_LINE_BYTES) */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *cd_dev_mem;
static size_t cd_dev_size;
static int cd_initialized;

static cd_line cd_cache[CD_MAX_LINES];
static unsigned long cd_regs[4];
static cd_request cd_reqs[CD_MAX_REQUESTS];

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    cd_dev_mem = dev_mem;
    cd_dev_size = dev_size;
    cd_initialized = 1;

    memset(cd_cache, 0, sizeof(cd_cache));
    memset(cd_regs, 0, sizeof(cd_regs));
    memset(cd_reqs, 0, sizeof(cd_reqs));
}

/* Find the slot caching line_index, or a free slot. Returns -1 when the line
 * is not cached and no slot is available. */
static int cd_find_slot(unsigned long line_index, int *existed)
{
    int free_slot = -1;
    int i;

    *existed = 0;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_cache[i].valid && cd_cache[i].line_index == line_index) {
            *existed = 1;
            return i;
        }
        if (!cd_cache[i].valid && free_slot < 0)
            free_slot = i;
    }
    return free_slot;
}

static long cd_range_ok(unsigned long off, unsigned long len)
{
    if (!cd_initialized || cd_dev_mem == NULL)
        return -CD_EFAULT;
    /* off + len must not wrap and must stay inside the device. */
    if (len == 0)
        return 0;
    if (off > cd_dev_size || len > cd_dev_size - off)
        return -CD_EFAULT;
    return 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char *out = dst;
    unsigned long pos;
    long rc;

    if (len != 0 && dst == NULL)
        return -CD_EINVAL;

    rc = cd_range_ok(off, len);
    if (rc < 0)
        return rc;

    for (pos = 0; pos < len; pos++) {
        unsigned long addr = off + pos;
        unsigned long line_index = addr / CD_LINE_BYTES;
        unsigned long in_line = addr % CD_LINE_BYTES;
        int existed = 0;
        int slot = cd_find_slot(line_index, &existed);

        if (existed)
            out[pos] = cd_cache[slot].data[in_line];
        else
            out[pos] = cd_dev_mem[addr];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = src;
    unsigned long pos;
    long rc;
    int touched[CD_MAX_LINES];
    int n_touched = 0;
    int i;

    if (len != 0 && src == NULL)
        return -CD_EINVAL;

    rc = cd_range_ok(off, len);
    if (rc < 0)
        return rc;
    if (len == 0)
        return 0;

    memset(touched, 0, sizeof(touched));

    /* First pass: make sure every line the write touches can be cached.
     * A failure rolls back every slot this call created, so the cache is
     * left unchanged on -CD_ENOSPC. */
    for (pos = 0; pos < len; pos++) {
        unsigned long addr = off + pos;
        unsigned long line_index = addr / CD_LINE_BYTES;
        int existed = 0;
        int slot = cd_find_slot(line_index, &existed);

        if (slot < 0) {
            for (i = 0; i < n_touched; i++) {
                int s = touched[i];
                if (s >= 0)
                    cd_cache[s].valid = 0;
            }
            return -CD_ENOSPC;
        }

        if (!existed) {
            unsigned long base = line_index * CD_LINE_BYTES;

            cd_cache[slot].valid = 1;
            cd_cache[slot].line_index = line_index;
            /* Whole-line snapshot: bytes outside this write keep the device's
             * current content so a partial write cannot disturb them. */
            memcpy(cd_cache[slot].data, cd_dev_mem + base, CD_LINE_BYTES);
            touched[n_touched++] = slot;
        } else if (n_touched < CD_MAX_LINES) {
            touched[n_touched++] = -1; /* already cached, nothing to roll back */
        }
    }

    /* Second pass: overlay the written bytes onto the cached lines. */
    for (pos = 0; pos < len; pos++) {
        unsigned long addr = off + pos;
        unsigned long line_index = addr / CD_LINE_BYTES;
        unsigned long in_line = addr % CD_LINE_BYTES;
        int existed = 0;
        int slot = cd_find_slot(line_index, &existed);

        cd_cache[slot].data[in_line] = in[pos];
    }

    return (long)len;
}

long cd_flush(void)
{
    long written = 0;
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int n = 0;
    int i;

    if (!cd_initialized || cd_dev_mem == NULL)
        return -CD_EFAULT;

    /* Push every dirty line back to device memory first. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_cache[i].valid) {
            unsigned long base = cd_cache[i].line_index * CD_LINE_BYTES;

            memcpy(cd_dev_mem + base, cd_cache[i].data, CD_LINE_BYTES);
            cd_cache[i].valid = 0;
            written++;
        }
    }

    /* Snapshot the requests pending when the flush started, then free their
     * slots before invoking any callback. A callback that re-enters the layer
     * (cd_submit/cd_write) therefore sees an empty request table, and anything
     * it submits is left for a later flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used) {
            ids[n] = i;
            fns[n] = cd_reqs[i].fn;
            args[n] = cd_reqs[i].arg;
            n++;
            cd_reqs[i].used = 0;
            cd_reqs[i].fn = NULL;
            cd_reqs[i].arg = NULL;
        }
    }

    for (i = 0; i < n; i++) {
        if (fns[i] != NULL)
            fns[i](ids[i], args[i]);
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (!cd_initialized)
        return -CD_EFAULT;
    if (reg < 0 || reg >= (int)(sizeof(cd_regs) / sizeof(cd_regs[0])))
        return -CD_EINVAL;
    /* Registers are 32 bits: reject what the hardware would truncate. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;

    cd_regs[reg] = value & 0xFFFFFFFFUL;
    return 0;
}

long cd_reg_read(int reg)
{
    if (!cd_initialized)
        return -CD_EFAULT;
    if (reg < 0 || reg >= (int)(sizeof(cd_regs) / sizeof(cd_regs[0])))
        return -CD_EINVAL;

    return (long)(cd_regs[reg] & 0xFFFFFFFFUL);
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    if (!cd_initialized)
        return -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used) {
            cd_reqs[i].used = 1;
            cd_reqs[i].fn = fn;
            cd_reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int count = 0;
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_cache[i].valid)
            count++;
    }
    return count;
}

int cd_pending_requests(void)
{
    int count = 0;
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            count++;
    }
    return count;
}
