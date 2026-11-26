/*
 * cachedev.c -- block cache + register layer in front of a simulated device.
 *
 * Model implemented here:
 *   - The cache holds ONLY dirty data: bytes the driver wrote and has not yet
 *     flushed.  Dirty state is tracked per byte inside a cache line (a line is
 *     "dirty" when at least one of its bytes is dirty, but a flush writes back
 *     only the bytes the driver actually wrote, so a DMA write to a neighbouring
 *     byte of the same line is never clobbered).
 *   - cd_read returns the cached byte for a byte the driver wrote and not yet
 *     flushed, and the device's current byte otherwise.
 *   - Device memory changes only on cd_flush().  A write that would need more
 *     clean line slots than exist is rejected with -CD_ENOSPC rather than
 *     silently evicting (eviction would touch device memory without a flush).
 *   - Registers are 32 bits wide; a value that does not fit is rejected with
 *     -CD_EINVAL instead of being truncated by the hardware.
 *   - Completion callbacks fire from inside cd_flush(), after the dirty bytes
 *     have reached device memory.  Requests pending when the flush started are
 *     snapshotted and retired before the callbacks run, so a callback may
 *     re-enter the layer (cd_submit/cd_write/cd_flush) safely and a request
 *     submitted from a callback is completed by a later flush.
 *
 * All bookkeeping lives in fixed static tables; no allocation, threads or
 * signals are used.
 */

#include "cachedev.h"

#define CD_REG_COUNT 4
#define CD_REG_MAX   0xFFFFFFFFUL

typedef struct {
    int valid;                    /* a dirty line occupies this slot */
    unsigned long block;          /* line number = off / CD_LINE_BYTES */
    unsigned long long mask;      /* bit i set => byte i is dirty (driver-written) */
    unsigned char data[CD_LINE_BYTES];
} cd_line_t;

typedef struct {
    int used;                     /* request submitted and not yet completed */
    cd_done_fn fn;
    void *arg;
} cd_req_t;

static unsigned char *g_mem;
static size_t g_size;

static cd_line_t g_lines[CD_MAX_LINES];
static unsigned long g_regs[CD_REG_COUNT];
static cd_req_t g_reqs[CD_MAX_REQUESTS];

/* ------------------------------------------------------------------ helpers */

static void line_reset(cd_line_t *l) {
    l->valid = 0;
    l->block = 0;
    l->mask = 0ULL;
}

static cd_line_t *line_find(unsigned long block) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid && g_lines[i].block == block)
            return &g_lines[i];
    }
    return NULL;
}

static cd_line_t *line_alloc(unsigned long block) {
    int i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid) {
            cd_line_t *l = &g_lines[i];
            l->valid = 1;
            l->block = block;
            l->mask = 0ULL;
            return l;
        }
    }
    return NULL;
}

/* off/len must lie wholly inside the device. */
static int range_ok(unsigned long off, unsigned long len) {
    if (len == 0)
        return 1;
    if (g_mem == NULL || g_size == 0)
        return 0;
    if (off > (unsigned long)g_size)
        return 0;
    if (len > (unsigned long)g_size - off)
        return 0;
    return 1;
}

/* ---------------------------------------------------------------- lifecycle */

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i;

    g_mem = dev_mem;
    g_size = dev_size;

    for (i = 0; i < CD_MAX_LINES; i++)
        line_reset(&g_lines[i]);
    for (i = 0; i < CD_REG_COUNT; i++)
        g_regs[i] = 0UL;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        g_reqs[i].used = 0;
        g_reqs[i].fn = NULL;
        g_reqs[i].arg = NULL;
    }
}

/* -------------------------------------------------------------- cache path */

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (len == 0)
        return 0;
    if (dst == NULL)
        return -CD_EFAULT;
    if (!range_ok(off, len))
        return -CD_EINVAL;

    for (i = 0; i < len; i++) {
        unsigned long o = off + i;
        unsigned long block = o / CD_LINE_BYTES;
        unsigned long idx = o % CD_LINE_BYTES;
        cd_line_t *l = line_find(block);

        if (l != NULL && (l->mask & (1ULL << idx)))
            d[i] = l->data[idx];      /* driver-written byte, not yet flushed */
        else
            d[i] = g_mem[o];          /* device's current byte (DMA included) */
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *s = (const unsigned char *)src;
    unsigned long start, end, b;
    int need = 0, free_slots = 0;
    int i;

    if (len == 0)
        return 0;
    if (src == NULL)
        return -CD_EFAULT;
    if (!range_ok(off, len))
        return -CD_EINVAL;

    start = off / CD_LINE_BYTES;
    end = (off + len - 1) / CD_LINE_BYTES;

    /* Feasibility first: never partially apply a write. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid)
            free_slots++;
    }
    for (b = start; b <= end; b++) {
        if (line_find(b) == NULL)
            need++;
    }
    if (need > free_slots)
        return -CD_ENOSPC;

    for (i = 0; i < (int)len; i++) {
        unsigned long o = off + (unsigned long)i;
        unsigned long block = o / CD_LINE_BYTES;
        unsigned long idx = o % CD_LINE_BYTES;
        cd_line_t *l = line_find(block);

        if (l == NULL)
            l = line_alloc(block);    /* guaranteed by the feasibility check */
        l->data[idx] = s[i];
        l->mask |= (1ULL << idx);
    }
    return (long)len;
}

long cd_flush(void) {
    int snap[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int n = 0;
    long written = 0;
    int i, j;

    /* Retire the requests that are pending right now, remembering their
     * callbacks, so that re-entrant work from a callback is not completed by
     * this flush and so their slots are free for cd_submit() from a callback. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used) {
            snap[n] = i;
            fns[n] = g_reqs[i].fn;
            args[n] = g_reqs[i].arg;
            n++;
            g_reqs[i].used = 0;
            g_reqs[i].fn = NULL;
            g_reqs[i].arg = NULL;
        }
    }

    /* Push the dirty bytes to device memory, then drop the dirty lines. */
    if (g_mem != NULL) {
        for (i = 0; i < CD_MAX_LINES; i++) {
            cd_line_t *l = &g_lines[i];
            if (!l->valid)
                continue;
            for (j = 0; j < CD_LINE_BYTES; j++) {
                if (l->mask & (1ULL << j)) {
                    unsigned long o = l->block * CD_LINE_BYTES + (unsigned long)j;
                    if (o < (unsigned long)g_size) {
                        g_mem[o] = l->data[j];
                        written++;
                    }
                }
            }
            line_reset(l);
        }
    } else {
        for (i = 0; i < CD_MAX_LINES; i++)
            line_reset(&g_lines[i]);
    }

    /* Completion callbacks run after the data has reached the device. */
    for (i = 0; i < n; i++) {
        if (fns[i] != NULL)
            fns[i](snap[i], args[i]);
    }

    return written;
}

/* ---------------------------------------------------------------- registers */

long cd_reg_write(int reg, unsigned long value) {
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    if (value > CD_REG_MAX)
        return -CD_EINVAL;      /* the register cannot hold it: reject, don't truncate */
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < 0 || reg >= CD_REG_COUNT)
        return -CD_EINVAL;
    return (long)(g_regs[reg] & CD_REG_MAX);
}

/* ------------------------------------------------------- requests / queries */

int cd_submit(cd_done_fn fn, void *arg) {
    int i;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_reqs[i].used) {
            g_reqs[i].used = 1;
            g_reqs[i].fn = fn;
            g_reqs[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int n = 0, i;
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].valid)
            n++;
    }
    return n;
}

int cd_pending_requests(void) {
    int n = 0, i;
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_reqs[i].used)
            n++;
    }
    return n;
}
