#include <string.h>
#include <stdint.h>

#include "cachedev.h"

/*
 * Fixed, statically owned state. No heap, no threads, no signals, no I/O.
 *
 * The cache is a fully associative table of CD_MAX_LINES entries. An occupied
 * entry is always a dirty line (the cache never holds clean lines): it stores
 * the line's device index (tag) and a private 64-byte copy of the whole line,
 * snapshotted from device memory the first time the line is dirtied. That
 * snapshot makes partial-line writes preserve the sibling bytes and lets reads
 * return cached bytes even after a concurrent DMA write to the device.
 */

struct cd_line {
    long          tag;                 /* device line index, or -1 if free   */
    unsigned char data[CD_LINE_BYTES]; /* private whole-line copy            */
};

struct cd_request {
    int        used;
    int        id;
    cd_done_fn fn;
    void      *arg;
};

static unsigned char *cd_dev;
static size_t         cd_dev_size;
static int            cd_have_dev;

static struct cd_line    cd_lines[CD_MAX_LINES];
static struct cd_request cd_reqs[CD_MAX_REQUESTS];
static uint32_t          cd_regs[4];
static int               cd_next_id;

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static struct cd_line *cd_find_line(unsigned long line_no)
{
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag == (long)line_no)
            return &cd_lines[i];
    }
    return NULL;
}

static struct cd_line *cd_alloc_line(unsigned long line_no)
{
    struct cd_line *l;
    unsigned long   line_start = line_no * CD_LINE_BYTES;
    size_t          avail;

    l = cd_find_line(line_no);
    if (l)
        return l;

    l = cd_find_line((unsigned long)-1); /* any free slot: tag == -1 */
    if (!l)
        return NULL;

    /*
     * Snapshot the current device content of the whole line so that bytes the
     * driver does not write keep their value, and so cached reads stay stable
     * even if the device DMAs new data into this line before the flush.
     */
    l->tag = (long)line_no;
    avail = cd_dev_size - line_start;
    if (avail > CD_LINE_BYTES)
        avail = CD_LINE_BYTES;
    memcpy(l->data, cd_dev + line_start, avail);
    return l;
}

/* Validate device registration, buffer and range. Returns 0 or -CD_*. */
static int cd_check_range(unsigned long off, unsigned long len, const void *buf)
{
    if (!cd_have_dev)
        return -CD_EFAULT;
    if (!buf)
        return -CD_EINVAL;
    if (len > cd_dev_size || off > cd_dev_size - len)
        return -CD_EFAULT;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

void cd_init(unsigned char *dev_mem, size_t dev_size)
{
    int i;

    cd_dev      = dev_mem;
    cd_dev_size = dev_size;
    cd_have_dev = (dev_mem != NULL && dev_size > 0);

    for (i = 0; i < CD_MAX_LINES; i++)
        cd_lines[i].tag = -1;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        cd_reqs[i].used = 0;
        cd_reqs[i].id   = 0;
        cd_reqs[i].fn   = NULL;
        cd_reqs[i].arg  = NULL;
    }

    for (i = 0; i < 4; i++)
        cd_regs[i] = 0;

    cd_next_id = 0;
}

long cd_read(unsigned long off, void *dst, unsigned long len)
{
    unsigned char  *out = dst;
    unsigned long   done = 0;
    int             err;

    err = cd_check_range(off, len, dst);
    if (err)
        return err;
    if (len == 0)
        return 0;

    while (done < len) {
        unsigned long        pos        = off + done;
        unsigned long        line_no    = pos / CD_LINE_BYTES;
        unsigned long        line_start = line_no * CD_LINE_BYTES;
        unsigned long        line_end   = line_start + CD_LINE_BYTES;
        unsigned long        chunk_end;
        unsigned long        chunk;
        struct cd_line      *l;

        if (line_end > cd_dev_size)
            line_end = cd_dev_size;
        chunk_end = line_end;
        if (chunk_end > off + len)
            chunk_end = off + len;
        chunk = chunk_end - pos;

        l = cd_find_line(line_no);
        if (l) {
            /* Dirty line: every byte comes from the cached copy. */
            memcpy(out + done, l->data + (pos - line_start), chunk);
        } else {
            memcpy(out + done, cd_dev + pos, chunk);
        }
        done += chunk;
    }

    return (long)len;
}

long cd_write(unsigned long off, const void *src, unsigned long len)
{
    const unsigned char *in = src;
    unsigned long        done = 0;
    int                  err;
    int                  need_new = 0;
    int                  free_slots = 0;
    int                  i;

    err = cd_check_range(off, len, src);
    if (err)
        return err;
    if (len == 0)
        return 0;

    /*
     * Dry run: every distinct line the range touches must either already be
     * cached or have a free slot. If the write cannot be cached in full,
     * reject it with -CD_ENOSPC before touching anything.
     */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag == -1)
            free_slots++;
    }
    {
        unsigned long first = off / CD_LINE_BYTES;
        unsigned long last  = (off + len - 1) / CD_LINE_BYTES;
        unsigned long ln;

        for (ln = first; ln <= last; ln++) {
            if (!cd_find_line(ln))
                need_new++;
        }
    }
    if (need_new > free_slots)
        return -CD_ENOSPC;

    while (done < len) {
        unsigned long        pos        = off + done;
        unsigned long        line_no    = pos / CD_LINE_BYTES;
        unsigned long        line_start = line_no * CD_LINE_BYTES;
        unsigned long        line_end   = line_start + CD_LINE_BYTES;
        unsigned long        chunk_end;
        unsigned long        chunk;
        struct cd_line      *l;

        if (line_end > cd_dev_size)
            line_end = cd_dev_size;
        chunk_end = line_end;
        if (chunk_end > off + len)
            chunk_end = off + len;
        chunk = chunk_end - pos;

        l = cd_alloc_line(line_no);
        if (!l) {
            /* Unreachable: the dry run guaranteed room. */
            return -CD_ENOSPC;
        }
        memcpy(l->data + (pos - line_start), in + done, chunk);
        done += chunk;
    }

    return (long)len;
}

long cd_flush(void)
{
    /*
     * Snapshot the requests pending when the flush started. Callbacks run only
     * after every dirty line has reached device memory, and a request submitted
     * from inside a callback lands in a slot outside this snapshot, so it is
     * completed by a later flush.
     */
    int snap_slot[CD_MAX_REQUESTS];
    int snap_id[CD_MAX_REQUESTS];
    int snap_count = 0;
    long written = 0;
    int  i;

    if (!cd_have_dev)
        return -CD_EFAULT;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used) {
            snap_slot[snap_count] = i;
            snap_id[snap_count]   = cd_reqs[i].id;
            snap_count++;
        }
    }

    /* Write back all dirty (and only dirty) lines, then drop them. */
    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag != -1) {
            unsigned long line_start =
                (unsigned long)cd_lines[i].tag * CD_LINE_BYTES;
            size_t        avail = cd_dev_size - line_start;

            if (avail > CD_LINE_BYTES)
                avail = CD_LINE_BYTES;
            memcpy(cd_dev + line_start, cd_lines[i].data, avail);
            cd_lines[i].tag = -1;
            written++;
        }
    }

    /* Complete exactly the requests that were pending at flush start. */
    for (i = 0; i < snap_count; i++) {
        int               slot = snap_slot[i];
        int               id   = snap_id[i];
        cd_done_fn        fn;
        void             *arg;

        if (!cd_reqs[slot].used || cd_reqs[slot].id != id)
            continue; /* defensive: slot state should be unchanged */

        fn  = cd_reqs[slot].fn;
        arg = cd_reqs[slot].arg;
        cd_reqs[slot].used = 0;
        cd_reqs[slot].fn   = NULL;
        cd_reqs[slot].arg  = NULL;

        if (fn)
            fn(id, arg); /* may re-enter cd_submit/cd_write/cd_read */
    }

    return written;
}

long cd_reg_write(int reg, unsigned long value)
{
    if (reg < 0 || reg >= 4)
        return -CD_EINVAL;
    /* The hardware would silently truncate; reject instead. */
    if (value > 0xFFFFFFFFUL)
        return -CD_EINVAL;

    cd_regs[reg] = (uint32_t)value;
    return 0;
}

long cd_reg_read(int reg)
{
    if (reg < 0 || reg >= 4)
        return -CD_EINVAL;
    return (long)cd_regs[reg];
}

int cd_submit(cd_done_fn fn, void *arg)
{
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (!cd_reqs[i].used) {
            cd_reqs[i].used = 1;
            cd_reqs[i].id   = cd_next_id++;
            cd_reqs[i].fn   = fn;
            cd_reqs[i].arg  = arg;
            return cd_reqs[i].id;
        }
    }
    return -1;
}

int cd_dirty_lines(void)
{
    int n = 0;
    int i;

    for (i = 0; i < CD_MAX_LINES; i++) {
        if (cd_lines[i].tag != -1)
            n++;
    }
    return n;
}

int cd_pending_requests(void)
{
    int n = 0;
    int i;

    for (i = 0; i < CD_MAX_REQUESTS; i++) {
        if (cd_reqs[i].used)
            n++;
    }
    return n;
}
