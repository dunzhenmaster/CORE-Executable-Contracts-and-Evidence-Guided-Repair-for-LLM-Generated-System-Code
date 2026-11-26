#include "cachedev.h"
#include <stdint.h>
#include <string.h>

typedef struct { int dirty; unsigned long base; unsigned char data[CD_LINE_BYTES]; } line_t;
typedef struct { int active; cd_done_fn fn; void *arg; } req_t;
static unsigned char *dev;
static size_t devsz;
static line_t lines[CD_MAX_LINES];
static uint32_t regs[4];
static req_t reqs[CD_MAX_REQUESTS];

static int hasdev(void) { return dev != NULL && devsz != 0; }
static int rangeok(unsigned long off, unsigned long len) {
    if (off > (unsigned long)devsz) return 0;
    return len <= (unsigned long)devsz - off;
}
static int findline(unsigned long base) {
    int i; for (i = 0; i < CD_MAX_LINES; ++i)
        if (lines[i].dirty && lines[i].base == base) return i;
    return -1;
}
static int dirtycount(void) {
    int i, n = 0; for (i = 0; i < CD_MAX_LINES; ++i) n += lines[i].dirty;
    return n;
}
static int addline(unsigned long base) {
    int i; size_t n;
    for (i = 0; i < CD_MAX_LINES; ++i) if (!lines[i].dirty) break;
    if (i == CD_MAX_LINES) return -1;
    lines[i].base = base;
    n = devsz - (size_t)base; if (n > CD_LINE_BYTES) n = CD_LINE_BYTES;
    if (n) memmove(lines[i].data, dev + (size_t)base, n);
    if (n < CD_LINE_BYTES) memset(lines[i].data + n, 0, CD_LINE_BYTES - n);
    lines[i].dirty = 1; return i;
}
void cd_init(unsigned char *dev_mem, size_t dev_size) {
    int i; dev = dev_mem; devsz = dev_size;
    for (i = 0; i < CD_MAX_LINES; ++i) {
        lines[i].dirty = 0; lines[i].base = 0;
        memset(lines[i].data, 0, CD_LINE_BYTES);
    }
    for (i = 0; i < 4; ++i) regs[i] = 0;
    for (i = 0; i < CD_MAX_REQUESTS; ++i) {
        reqs[i].active = 0; reqs[i].fn = NULL; reqs[i].arg = NULL;
    }
}

long cd_read(unsigned long off, void *dst, unsigned long len) {
    unsigned long cur, left; unsigned char *out;
    if (!hasdev()) return -CD_EFAULT;
    if (!rangeok(off, len)) return -CD_EFAULT;
    if (!dst) return -CD_EINVAL;
    if (!len) return 0;
    cur = off; left = len; out = (unsigned char *)dst;
    while (left) {
        unsigned long base = cur - cur % CD_LINE_BYTES;
        unsigned long lo = cur - base;
        unsigned long avail = CD_LINE_BYTES - lo;
        unsigned long chunk = left < avail ? left : avail;
        int s = findline(base);
        if (s >= 0) memmove(out, lines[s].data + (size_t)lo, (size_t)chunk);
        else memmove(out, dev + (size_t)cur, (size_t)chunk);
        out += (size_t)chunk; cur += chunk; left -= chunk;
    }
    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len) {
    unsigned long cur, left, need = 0, needed[CD_MAX_LINES + 1];
    int i, free_lines; const unsigned char *in;
    if (!hasdev()) return -CD_EFAULT;
    if (!rangeok(off, len)) return -CD_EFAULT;
    if (!src) return -CD_EINVAL;
    if (!len) return 0;

    cur = off; left = len;
    while (left) {
        unsigned long base = cur - cur % CD_LINE_BYTES;
        unsigned long lo = cur - base;
        unsigned long avail = CD_LINE_BYTES - lo;
        unsigned long chunk = left < avail ? left : avail;
        if (findline(base) < 0) {
            int seen = 0;
            for (i = 0; i < (int)need; ++i)
                if (needed[i] == base) { seen = 1; break; }
            if (!seen) {
                if (need == CD_MAX_LINES + 1) return -CD_ENOSPC;
                needed[need++] = base;
            }
        }
        cur += chunk; left -= chunk;
    }
    free_lines = CD_MAX_LINES - dirtycount();
    if (need > (unsigned long)free_lines) return -CD_ENOSPC;

    cur = off; left = len; in = (const unsigned char *)src;
    while (left) {
        unsigned long base = cur - cur % CD_LINE_BYTES;
        unsigned long lo = cur - base;
        unsigned long avail = CD_LINE_BYTES - lo;
        unsigned long chunk = left < avail ? left : avail;
        int s = findline(base);
        if (s < 0) s = addline(base);
        if (s < 0) return -CD_ENOSPC;
        memmove(lines[s].data + (size_t)lo, in, (size_t)chunk);
        in += (size_t)chunk; cur += chunk; left -= chunk;
    }
    return (long)len;
}

long cd_flush(void) {
    int i, n = 0, pc = 0, ids[CD_MAX_REQUESTS];
    cd_done_fn fns[CD_MAX_REQUESTS]; void *args[CD_MAX_REQUESTS];
    if (!hasdev()) return -CD_EFAULT;
    for (i = 0; i < CD_MAX_REQUESTS; ++i) if (reqs[i].active) {
        ids[pc] = i; fns[pc] = reqs[i].fn; args[pc] = reqs[i].arg; ++pc;
        reqs[i].active = 0; reqs[i].fn = NULL; reqs[i].arg = NULL;
    }
    for (i = 0; i < CD_MAX_LINES; ++i) if (lines[i].dirty) {
        size_t bytes = devsz - (size_t)lines[i].base;
        if (bytes > CD_LINE_BYTES) bytes = CD_LINE_BYTES;
        if (bytes) memmove(dev + (size_t)lines[i].base, lines[i].data, bytes);
        lines[i].dirty = 0; lines[i].base = 0; ++n;
    }
    for (i = 0; i < pc; ++i) if (fns[i]) fns[i](ids[i], args[i]);
    return (long)n;
}

long cd_reg_write(int reg, unsigned long value) {
    if (!hasdev()) return -CD_EFAULT;
    if (reg < 0 || reg >= 4) return -CD_EINVAL;
    if (value > (unsigned long)UINT32_MAX) return -CD_EINVAL;
    regs[reg] = (uint32_t)value; return 0;
}
long cd_reg_read(int reg) {
    if (!hasdev()) return -CD_EFAULT;
    if (reg < 0 || reg >= 4) return -CD_EINVAL;
    return (long)regs[reg];
}
int cd_submit(cd_done_fn fn, void *arg) {
    int i;
    for (i = 0; i < CD_MAX_REQUESTS; ++i) if (!reqs[i].active) {
        reqs[i].active = 1; reqs[i].fn = fn; reqs[i].arg = arg; return i;
    }
    return -1;
}
int cd_dirty_lines(void) { return dirtycount(); }
int cd_pending_requests(void) {
    int i, n = 0; for (i = 0; i < CD_MAX_REQUESTS; ++i) n += reqs[i].active;
    return n;
}
