/*
 * Reference implementation for the *thin* contract (own_case_devdrv_thin).
 *
 * Per-byte pending-write tracking: a line records which of its bytes the driver has
 * written and not yet flushed; those bytes shadow device memory, every other byte is
 * read straight from device memory (so a DMA write is always visible).
 */
#include "cachedev.h"

typedef struct {
    int valid;
    unsigned long line;
    unsigned long long pending;        /* bit i set: byte i was written, not flushed */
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
        g_lines[i].pending = 0;
    }
    for (int i = 0; i < CD_MAX_REQUESTS; i++) { g_fn[i] = NULL; g_arg[i] = NULL; }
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

static int line_bytes_in_device(unsigned long line) {
    unsigned long start = line * CD_LINE_BYTES;
    if (start >= (unsigned long)g_size) return 0;
    unsigned long n = (unsigned long)g_size - start;
    return (int)(n > CD_LINE_BYTES ? CD_LINE_BYTES : n);
}

static int line_flush(cache_line *l) {
    int n = line_bytes_in_device(l->line);
    for (int i = 0; i < n; i++)
        if (l->pending & (1ULL << i)) g_dev[l->line * CD_LINE_BYTES + (unsigned long)i] = l->data[i];
    l->valid = 0;
    l->pending = 0;
    return 0;
}

static unsigned char g_rcache[4096];
static unsigned char g_rvalid[4096];

long cd_read(unsigned long off, void *dst, unsigned long len) {
    if (!range_ok(off, len)) return -CD_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CD_EINVAL;
    unsigned char *d = (unsigned char *)dst;
    /* VARIANT: bytes read from the device are kept and served from the read cache */
    if (off + len <= sizeof g_rcache) {
        for (unsigned long i = 0; i < len; i++) {
            if (!g_rvalid[off + i]) { g_rcache[off + i] = g_dev[off + i]; g_rvalid[off + i] = 1; }
            d[i] = g_rcache[off + i];
        }
        return (long)len;
    }
    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long li = pos / CD_LINE_BYTES;
        unsigned bit = (unsigned)(pos % CD_LINE_BYTES);
        cache_line *l = line_find(li);
        if (l && (l->pending & (1ULL << bit))) d[i] = l->data[bit];
        else d[i] = g_dev[pos];
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    if (!range_ok(off, len)) return -CD_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CD_EINVAL;
    /* pre-check capacity for the lines this range newly needs (all-or-nothing) */
    unsigned long need[CD_MAX_LINES];
    int nneed = 0;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long li = (off + i) / CD_LINE_BYTES;
        if (line_find(li)) continue;
        int seen = 0;
        for (int k = 0; k < nneed; k++) if (need[k] == li) seen = 1;
        if (!seen) {
            if (nneed >= CD_MAX_LINES) return -CD_ENOSPC;
            need[nneed++] = li;
        }
    }
    int free_slots = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) if (!g_lines[i].valid) free_slots++;
    if (nneed > free_slots) return -CD_ENOSPC;
    const unsigned char *s = (const unsigned char *)src;
    for (unsigned long i = 0; i < len; i++) {
        unsigned long pos = off + i;
        unsigned long li = pos / CD_LINE_BYTES;
        unsigned bit = (unsigned)(pos % CD_LINE_BYTES);
        cache_line *l = line_find(li);
        if (!l) {
            l = line_alloc();
            if (!l) return -CD_ENOSPC;
            l->valid = 1;
            l->line = li;
            l->pending = 0;
        }
        l->data[bit] = s[i];
        l->pending |= (1ULL << bit);
    }
    return (long)len;
}

long cd_flush(void) {
    if (g_dev == NULL) return -CD_EFAULT;
    long flushed = 0;
    for (int i = 0; i < CD_MAX_LINES; i++) {
        if (!g_lines[i].valid) continue;
        line_flush(&g_lines[i]);
        flushed++;
    }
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
    g_regs[reg] = value & 0xFFFFFFFFUL;   /* the register holds exactly 32 bits */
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
    for (int i = 0; i < CD_MAX_LINES; i++)
        if (g_lines[i].valid && g_lines[i].pending) n++;
    return n;
}

int cd_pending_requests(void) { return g_req_n; }
