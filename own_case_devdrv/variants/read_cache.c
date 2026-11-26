/*
 * Reference implementation of cachedev.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 */
#include "cachedev.h"

typedef struct {
    int valid;                      /* a line is either absent or present-and-dirty */
    unsigned long line;             /* line index inside the device */
    unsigned char data[CD_LINE_BYTES];
} cache_line;

static unsigned char *g_dev;
static size_t g_size;
static cache_line g_lines[CD_MAX_LINES];

static cd_done_fn g_fn[CD_MAX_REQUESTS];
static void *g_arg[CD_MAX_REQUESTS];
static int g_req_n;

static unsigned long g_regs[4];

void cd_init(unsigned char *dev_mem, size_t dev_size) {
    g_dev = dev_mem;
    g_size = dev_size;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        g_lines[i].valid = 0;
        g_lines[i].line = 0;
    }
    for (int i = 0; i < CD_MAX_REQUESTS; i++) {
        g_fn[i] = NULL;
        g_arg[i] = NULL;
    }
    g_req_n = 0;
    for (int i = 0; i < 4; i++) g_regs[i] = 0;
}

static int range_ok(unsigned long off, unsigned long len) {
    if (g_dev == NULL || g_size == 0) return 0;
    if (off > (unsigned long)g_size) return 0;
    if (len > (unsigned long)g_size - off) return 0;
    return 1;
}

static cache_line *line_find(unsigned long line) {
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid && g_lines[i].line == line) return &g_lines[i];
    return NULL;
}

static cache_line *line_alloc(void) {
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (!g_lines[i].valid) return &g_lines[i];
    return NULL;
}

static void line_writeback(cache_line *l) {
    if (l->line * CD_LINE_BYTES < (unsigned long)g_size) {
        size_t n = (size_t)g_size - (size_t)(l->line * CD_LINE_BYTES);
        if (n > CD_LINE_BYTES) n = CD_LINE_BYTES;
        for (size_t i = 0; i < n; i++) g_dev[l->line * CD_LINE_BYTES + i] = l->data[i];
    }
    l->valid = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    if (!range_ok(off, len)) return -CD_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CD_EINVAL;
    unsigned char *d = (unsigned char *)dst;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        cache_line *l = line_find(pos / CD_LINE_BYTES);
        if (!l) {
            /* VARIANT: reads are cached as if they were clean lines */
            l = line_alloc();
            if (l) {
                l->valid = 1;
                l->line = pos / CD_LINE_BYTES;
                for (int k = 0; k < CD_LINE_BYTES; k++) {
                    unsigned long p = l->line * CD_LINE_BYTES + (unsigned long)k;
                    l->data[k] = (p < (unsigned long)g_size) ? g_dev[p] : 0;
                }
            }
        }
        d[i] = l ? l->data[pos % CD_LINE_BYTES] : g_dev[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    if (!range_ok(off, len)) return -CD_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CD_EINVAL;
    const unsigned char *s = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long idx = pos / CD_LINE_BYTES;
        cache_line *l = line_find(idx);
        if (!l) {
            l = line_alloc();
            if (!l) {
                /* make room by writing back one dirty line */
                for (int k = 0; k < CD_MAX_LINES; k++) {
                    if (g_lines[k].valid) { line_writeback(&g_lines[k]); break; }
                }
                l = line_alloc();
                if (!l) return -CD_ENOSPC;
            }
            /* read for ownership: seed the line with the device content */
            l->valid = 1;
            l->line = idx;
            for (int k = 0; k < CD_LINE_BYTES; k++) {
                unsigned long p = idx * CD_LINE_BYTES + (unsigned long)k;
                l->data[k] = (p < (unsigned long)g_size) ? g_dev[p] : 0;
            }
        }
        l->data[pos % CD_LINE_BYTES] = s[i];
    }
    return (long)len;
}

long cd_flush(void) {
    if (g_dev == NULL) return -CD_EFAULT;
    long flushed = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid) continue;
        line_writeback(&g_lines[i]);
        flushed++;
    }
    /* snapshot the pending requests so that re-entrant submits are not lost */
    int n = g_req_n;
    cd_done_fn fns[CD_MAX_REQUESTS];
    void *args[CD_MAX_REQUESTS];
    for (int i = 0; i < n; i++) { fns[i] = g_fn[i]; args[i] = g_arg[i]; }
    g_req_n = 0;
    for (int i = 0; i < n; i++) fns[i](i, args[i]);
    return flushed;
}

long cd_reg_write(int reg, unsigned long value) {
    if (reg < 0 || reg > 3) return -CD_EINVAL;
    if (value > 0xFFFFFFFFUL) return -CD_EINVAL;
    g_regs[reg] = value & 0xFFFFFFFFUL;
    return 0;
}

long cd_reg_read(int reg) {
    if (reg < 0 || reg > 3) return -CD_EINVAL;
    return (long)g_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg) {
    if (fn == NULL) return -1;
    if (g_req_n >= CD_MAX_REQUESTS) return -1;
    int id = g_req_n;
    g_fn[id] = fn;
    g_arg[id] = arg;
    g_req_n++;
    return id;
}

int cd_dirty_lines(void) {
    int n = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) if (g_lines[i].valid) n++;
    return n;
}

int cd_pending_requests(void) { return g_req_n; }
