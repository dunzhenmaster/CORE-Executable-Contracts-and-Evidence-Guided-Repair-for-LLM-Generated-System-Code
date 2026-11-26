#include "cachedev.h"

#include <stddef.h>

/*
 * Implementation notes
 * --------------------
 * The cache holds dirty lines only (CD_MAX_LINES slots of CD_LINE_BYTES bytes).
 * A line is "read for ownership" when it is dirtied: its content is snapshotted
 * from device memory at that moment, so bytes the current write does not cover
 * keep their previous (logical) content. Reads never fill the cache: a byte is
 * taken from a dirty line if that line is dirty, and from device memory
 * otherwise, so device-side DMA writes are always visible for clean lines.
 *
 * When the cache is full, the lowest-numbered dirty line is written back to the
 * device to free a slot; no data is ever dropped.
 *
 * Requests are completed from cd_flush() in submission order, exactly once.
 * The whole batch is detached from the request table before any callback runs,
 * so a re-entering callback (which may cd_submit/cd_read/cd_write/cd_flush)
 * cannot cause a request of this batch to be completed twice or lost.
 */

typedef struct {
    int valid;                        /* 1 while the line holds dirty data */
    unsigned long lineno;            /* device line number (off / CD_LINE_BYTES) */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

static unsigned char *dev_mem;
static size_t dev_size;

static cd_line lines[CD_MAX_LINES];

static long regs[4];

static int req_used[CD_MAX_REQUESTS];
static cd_done_fn req_fn[CD_MAX_REQUESTS];
static void *req_arg[CD_MAX_REQUESTS];
static unsigned long req_seq[CD_MAX_REQUESTS];
static unsigned long seq_counter;

static int dev_ok(void) {
    return dev_mem != NULL && dev_size != 0;
}

static unsigned long line_base(unsigned long lineno) {
    return lineno * (unsigned long)CD_LINE_BYTES;
}

/* Number of bytes of a line that are inside the device. */
static size_t line_span(unsigned long base) {
    size_t span = (size_t)CD_LINE_BYTES;

    if (base >= (unsigned long)dev_size) {
        return 0;
    }
    if (dev_size - (size_t)base < span) {
        span = dev_size - (size_t)base;
    }
    return span;
}

static cd_line *line_find(unsigned long lineno) {
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid && lines[i].lineno == lineno) {
            return &lines[i];
        }
    }
    return NULL;
}

/* Write a dirty line back to the device and drop it from the cache. */
static void line_store(cd_line *l) {
    unsigned long base = line_base(l->lineno);
    size_t span = line_span(base);
    size_t j;

    for (j = 0; j < span; j++) {
        dev_mem[(size_t)base + j] = l->data[j];
    }
    l->valid = 0;
}

/* Find the dirty line for lineno, allocating (and reading for ownership) it if
 * needed. Never fails as long as CD_MAX_LINES > 0: a full cache always has a
 * dirty line that can be written back. */
static cd_line *line_get(unsigned long lineno) {
    cd_line *l = line_find(lineno);
    unsigned long base;
    size_t span;
    size_t j;
    int idx;

    if (l != NULL) {
        return l;
    }

    idx = -1;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!lines[i].valid) {
            idx = i;
            break;
        }
    }

    if (idx < 0) {
        int victim = -1;

        for (int i = 0; i < CD_MAX_LINES; i++) {
            if (!lines[i].valid) {
                continue;
            }
            if (victim < 0 || lines[i].lineno < lines[victim].lineno) {
                victim = i;
            }
        }
        if (victim < 0) {
            return NULL; /* unreachable */
        }
        line_store(&lines[victim]);
        idx = victim;
    }

    l = &lines[idx];
    base = line_base(lineno);
    span = line_span(base);

    /* read-for-ownership: the bytes not covered by this write keep the
     * device's current content. */
    for (j = 0; j < span; j++) {
        l->data[j] = dev_mem[(size_t)base + j];
    }
    for (; j < (size_t)CD_LINE_BYTES; j++) {
        l->data[j] = 0; /* beyond the end of the device; never observable */
    }

    l->lineno = lineno;
    l->valid = 1;
    return l;
}

void cd_init(unsigned char *mem, size_t size) {
    int i;

    if (mem == NULL || size == 0) {
        dev_mem = NULL;
        dev_size = 0;
    } else {
        dev_mem = mem;
        dev_size = size;
    }

    for (i = 0; i < CD_MAX_LINES; i++) {
        lines[i].valid = 0;
        lines[i].lineno = 0;
        for (size_t j = 0; j < (size_t)CD_LINE_BYTES; j++) {
            lines[i].data[j] = 0;
        }
    }

    for (i = 0; i < 4; i++) {
        regs[i] = 0;
    }

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        req_used[i] = 0;
        req_fn[i] = NULL;
        req_arg[i] = NULL;
        req_seq[i] = 0;
    }
    seq_counter = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    if (!dev_ok()) {
        return -CD_EFAULT;
    }
    if (off > (unsigned long)dev_size ||
        len > (unsigned long)dev_size - off) {
        return -CD_EFAULT;
    }
    if (len == 0) {
        return 0; /* no-op success; dst is not inspected */
    }
    if (d == NULL) {
        return -CD_EINVAL;
    }

    for (i = 0; i < len; i++) {
        unsigned long pos = off + i;
        cd_line *l = line_find(pos / (unsigned long)CD_LINE_BYTES);

        if (l != NULL) {
            d[i] = l->data[pos % (unsigned long)CD_LINE_BYTES];
        } else {
            d[i] = dev_mem[pos];
        }
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *s = (const unsigned char *)src;
    unsigned long i;

    if (!dev_ok()) {
        return -CD_EFAULT;
    }
    if (off > (unsigned long)dev_size ||
        len > (unsigned long)dev_size - off) {
        return -CD_EFAULT;
    }
    if (len == 0) {
        return 0; /* no-op success; src is not inspected */
    }
    if (s == NULL) {
        return -CD_EINVAL;
    }

    /* Range was validated up front, so a failure here cannot leave the cache
     * partially dirtied. */
    for (i = 0; i < len; i++) {
        unsigned long pos = off + i;
        cd_line *l = line_get(pos / (unsigned long)CD_LINE_BYTES);

        if (l == NULL) {
            return -CD_ENOSPC; /* unreachable: eviction always frees a slot */
        }
        l->data[pos % (unsigned long)CD_LINE_BYTES] = s[i];
    }
    return (long)len;
}

long cd_flush(void) {
    int ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int n = 0;
    int i;
    long flushed = 0;

    if (!dev_ok()) {
        return -CD_EFAULT;
    }

    /* Snapshot the requests pending when this flush started. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_used[i]) {
            ids[n++] = i;
        }
    }

    /* Order them by submission sequence (insertion sort; tables are tiny). */
    for (i = 1; i < n; i++) {
        int key = ids[i];
        int j = i - 1;

        while (j >= 0 && req_seq[ids[j]] > req_seq[key]) {
            ids[j + 1] = ids[j];
            j--;
        }
        ids[j + 1] = key;
    }

    /* Write dirty lines back to the device in ascending line order, then
     * discard them: the cache keeps dirty data only. */
    for (;;) {
        int best = -1;

        for (i = 0; i < CD_MAX_LINES; i++) {
            if (!lines[i].valid) {
                continue;
            }
            if (best < 0 || lines[i].lineno < lines[best].lineno) {
                best = i;
            }
        }
        if (best < 0) {
            break;
        }
        line_store(&lines[best]);
        flushed++;
    }

    /* Detach the whole batch before running callbacks: a callback that
     * re-enters cd_flush() must not complete any of these again. */
    for (i = 0; i < n; i++) {
        fns[i] = req_fn[ids[i]];
        args[i] = req_arg[ids[i]];
    }
    for (i = 0; i < n; i++) {
        req_used[ids[i]] = 0;
        req_fn[ids[i]] = NULL;
        req_arg[ids[i]] = NULL;
        req_seq[ids[i]] = 0;
    }

    for (i = 0; i < n; i++) {
        cd_done_fn fn = fns[i];

        if (fn != NULL) {
            fn(ids[i], args[i]);
        }
    }

    return flushed;
}

long cd_reg_write(int reg, unsigned long value) {
    if (reg != CD_REG_CTRL && reg != CD_REG_STATUS &&
        reg != CD_REG_BLKCNT && reg != CD_REG_BLKNO) {
        return -CD_EINVAL;
    }
    /* The register is 32 bits wide; reject rather than let hardware truncate. */
    if ((unsigned long)(unsigned int)value != value) {
        return -CD_EINVAL;
    }
    regs[reg] = (long)value;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < CD_REG_CTRL || reg > CD_REG_BLKNO) {
        return -CD_EINVAL;
    }
    return regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    int i;

    if (fn == NULL) {
        return -1;
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!req_used[i]) {
            seq_counter++;
            req_used[i] = 1;
            req_fn[i] = fn;
            req_arg[i] = arg;
            req_seq[i] = seq_counter;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int count = 0;
    int i;

    if (!dev_ok()) {
        return 0;
    }
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (lines[i].valid) {
            count++;
        }
    }
    return count;
}

int cd_pending_requests(void) {
    int count = 0;
    int i;

    if (!dev_ok()) {
        return 0;
    }
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (req_used[i]) {
            count++;
        }
    }
    return count;
}
