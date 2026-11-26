/*
 * cachedev.c - write-back block cache and 32-bit register layer.
 *
 * The cache stores only dirty lines, each as a whole-line snapshot taken when the
 * line first becomes dirty.  All bookkeeping lives in static fixed tables.
 */

#include "cachedev.h"

#include <string.h>

#define CD_NUM_REGS 4

typedef struct {
    int used;                    /* slot holds a dirty line */
    unsigned long index;         /* line number: byte offset / CD_LINE_BYTES */
    unsigned char data[CD_LINE_BYTES];
} cd_line;

typedef struct {
    int used;
    cd_done_fn fn;
    void *arg;
} cd_request;

static unsigned char *g_dev;     /* device region, NULL when none registered */
static size_t g_dev_size;
static cd_line g_lines[CD_MAX_LINES];
static cd_request g_requests[CD_MAX_REQUESTS];
static unsigned long g_regs[CD_NUM_REGS];

/* Number of bytes of line `index` that actually lie inside the device. */
static unsigned long line_valid_bytes(unsigned long index) {
    unsigned long start = index * (unsigned long)CD_LINE_BYTES;
    unsigned long valid = (unsigned long)CD_LINE_BYTES;

    if (start >= (unsigned long)g_dev_size) {
        return 0;
    }
    if (valid > (unsigned long)g_dev_size - start) {
        valid = (unsigned long)g_dev_size - start;
    }
    return valid;
}

static int range_ok(unsigned long off, unsigned long len) {
    if (g_dev == NULL) {
        return 0;
    }
    if (off > (unsigned long)g_dev_size) {
        return 0;
    }
    if (len > (unsigned long)g_dev_size - off) {
        return 0;
    }
    return 1;
}

static cd_line *find_dirty(unsigned long index) {
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used && g_lines[i].index == index) {
            return &g_lines[i];
        }
    }
    return NULL;
}

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    g_dev = dev_mem;
    g_dev_size = (dev_mem != NULL) ? dev_size : 0;
    memset(g_lines, 0, sizeof g_lines);
    memset(g_requests, 0, sizeof g_requests);
    memset(g_regs, 0, sizeof g_regs);
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned char *out = (unsigned char *)dst;
    unsigned long done = 0;

    if (g_dev == NULL) {
        return -CD_EFAULT;
    }
    if (!range_ok(off, len)) {
        return -CD_EFAULT;
    }
    if (dst == NULL) {
        return -CD_EINVAL;
    }

    while (done < len) {
        unsigned long pos = off + done;
        unsigned long index = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long start = index * (unsigned long)CD_LINE_BYTES;
        unsigned long in_line = pos - start;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - in_line;
        cd_line *line;

        if (chunk > len - done) {
            chunk = len - done;
        }
        line = find_dirty(index);
        if (line != NULL) {
            memcpy(out + done, line->data + in_line, chunk);
        } else {
            memcpy(out + done, g_dev + pos, chunk);
        }
        done += chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    const unsigned char *in = (const unsigned char *)src;
    cd_line staged[CD_MAX_LINES];
    unsigned long done = 0;

    if (g_dev == NULL) {
        return -CD_EFAULT;
    }
    if (!range_ok(off, len)) {
        return -CD_EFAULT;
    }
    if (src == NULL) {
        return -CD_EINVAL;
    }

    /* Stage every change so a failure leaves the cache untouched. */
    memcpy(staged, g_lines, sizeof g_lines);

    while (done < len) {
        unsigned long pos = off + done;
        unsigned long index = pos / (unsigned long)CD_LINE_BYTES;
        unsigned long start = index * (unsigned long)CD_LINE_BYTES;
        unsigned long in_line = pos - start;
        unsigned long chunk = (unsigned long)CD_LINE_BYTES - in_line;
        cd_line *line = NULL;
        int free_slot = -1;
        int i;

        if (chunk > len - done) {
            chunk = len - done;
        }

        for (i = 0; i < CD_MAX_LINES; i++) {
            if (staged[i].used && staged[i].index == index) {
                line = &staged[i];
                break;
            }
            if (!staged[i].used && free_slot < 0) {
                free_slot = i;
            }
        }

        if (line == NULL) {
            unsigned long valid;

            if (free_slot < 0) {
                return -CD_ENOSPC;
            }
            line = &staged[free_slot];
            memset(line->data, 0, sizeof line->data);
            valid = line_valid_bytes(index);
            if (valid > 0) {
                memcpy(line->data, g_dev + start, valid);
            }
            line->index = index;
            line->used = 1;
        }

        memcpy(line->data + in_line, in + done, chunk);
        done += chunk;
    }

    memcpy(g_lines, staged, sizeof g_lines);
    return (long)len;
}

long cd_flush(void) {
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    int ids[CD_MAX_REQUESTS];
    int count = 0;
    int written = 0;
    int i;

    if (g_dev == NULL) {
        return -CD_EFAULT;
    }

    /* Write back every line that was dirty when the flush started. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        unsigned long index;
        unsigned long start;
        unsigned long valid;

        if (!g_lines[i].used) {
            continue;
        }
        index = g_lines[i].index;
        start = index * (unsigned long)CD_LINE_BYTES;
        valid = line_valid_bytes(index);
        if (valid > 0) {
            memcpy(g_dev + start, g_lines[i].data, valid);
        }
        g_lines[i].used = 0;
        written++;
    }

    /* Snapshot the pending requests: those submitted from a callback belong to
     * a later flush. */
    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used) {
            fns[count] = g_requests[i].fn;
            args[count] = g_requests[i].arg;
            ids[count] = i;
            count++;
        }
    }
    for (i = 0; i < count; i++) {
        g_requests[ids[i]].used = 0;
        g_requests[ids[i]].fn = NULL;
        g_requests[ids[i]].arg = NULL;
    }
    for (i = 0; i < count; i++) {
        if (fns[i] != NULL) {
            fns[i](ids[i], args[i]);
        }
    }

    return (long)written;
}

long cd_reg_write(int reg, unsigned long value) {
    if (g_dev == NULL) {
        return -CD_EFAULT;
    }
    if (reg < 0 || reg >= CD_NUM_REGS) {
        return -CD_EINVAL;
    }
    if (value > 0xFFFFFFFFUL) {
        return -CD_EINVAL;
    }
    g_regs[reg] = value;
    return 0;
}

long cd_reg_read(int reg) {
    if (g_dev == NULL) {
        return -CD_EFAULT;
    }
    if (reg < 0 || reg >= CD_NUM_REGS) {
        return -CD_EINVAL;
    }
    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!g_requests[i].used) {
            g_requests[i].used = 1;
            g_requests[i].fn = fn;
            g_requests[i].arg = arg;
            return i;
        }
    }
    return -1;
}

int cd_dirty_lines(void) {
    int i;
    int n = 0;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (g_lines[i].used) {
            n++;
        }
    }
    return n;
}

int cd_pending_requests(void) {
    int i;
    int n = 0;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (g_requests[i].used) {
            n++;
        }
    }
    return n;
}
