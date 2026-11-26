/*
 * wmem.c - a weakly ordered machine with mailboxes (deterministic,
 * single-threaded model). All state lives in fixed tables and statics owned
 * by this layer: no system allocator, no threads, no signals.
 */
#include "wmem.h"

/* Per-core store buffer capacity: comfortably above WM_SBUF plus the
 * layer's own internal use. */
#define SBUF_CAP 1024

struct sbuf_entry {
    int addr;        /* -1 when never used; machine word the store targets */
    unsigned value;  /* the stored value */
};

static unsigned g_mem[WM_ADDRS];                 /* committed machine words */
static int g_sbuf_cnt[WM_CORES];                 /* buffered store counts */
static struct sbuf_entry g_sbuf[WM_CORES][SBUF_CAP]; /* per-core buffers */

static int valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }

int wm_init(void) {
    int i, j;
    for (i = 0; i < WM_ADDRS; i++)
        g_mem[i] = 0;
    for (i = 0; i < WM_CORES; i++) {
        g_sbuf_cnt[i] = 0;
        for (j = 0; j < SBUF_CAP; j++) {
            g_sbuf[i][j].addr = -1;
            g_sbuf[i][j].value = 0;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    int n;
    if (!valid_core(core) || !valid_addr(addr))
        return -WM_EINVAL;
    n = g_sbuf_cnt[core];
    if (n >= SBUF_CAP)
        return -WM_EINVAL;
    g_sbuf[core][n].addr = addr;
    g_sbuf[core][n].value = value;
    g_sbuf_cnt[core] = n + 1;
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;
    if (!valid_core(core) || !valid_addr(addr))
        return 0;
    /* Newest buffered store to `addr` wins; otherwise the committed word. */
    for (i = g_sbuf_cnt[core] - 1; i >= 0; i--) {
        if (g_sbuf[core][i].addr == addr)
            return g_sbuf[core][i].value;
    }
    return g_mem[addr];
}

int wm_fence(int core) {
    int i;
    if (!valid_core(core))
        return -WM_EINVAL;
    /* Publish every buffered store in issue order, then empty the buffer. */
    for (i = 0; i < g_sbuf_cnt[core]; i++)
        g_mem[g_sbuf[core][i].addr] = g_sbuf[core][i].value;
    g_sbuf_cnt[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i, j, n;
    if (!valid_core(core) || !valid_addr(addr))
        return 0;
    n = g_sbuf_cnt[core];
    /* Oldest buffered store to `addr` becomes visible; the interconnect may
     * advance a buffer out of issue order across different addresses. */
    for (i = 0; i < n; i++) {
        if (g_sbuf[core][i].addr == addr) {
            g_mem[addr] = g_sbuf[core][i].value;
            for (j = i + 1; j < n; j++)
                g_sbuf[core][j - 1] = g_sbuf[core][j];
            g_sbuf_cnt[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!valid_addr(addr))
        return 0;
    return g_mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    if (!valid_core(core) || slot < 0 || slot >= WM_SLOTS)
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;
    /* Buffer the payload, then fence: the payload is fully committed before
     * the readiness word is even stored, so whenever any core observes the
     * flag it also observes the complete payload. */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_fence(core);
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i, len;
    /* Arguments are judged before the slot is looked at. */
    if (!valid_core(core) || slot < 0 || slot >= WM_SLOTS)
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    len = (int)wm_load(core, WM_SLOT_FLAG(slot));
    if (len == 0)
        return 0; /* slot free: caller's buffer untouched */
    if (words < len)
        return -WM_EINVAL; /* too small: consume nothing */
    for (i = 0; i < len; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    /* Consume the message: clear the readiness word and publish it, so the
     * slot is free again for every core, not only the caller. */
    wm_store(core, WM_SLOT_FLAG(slot), 0);
    wm_fence(core);
    return len;
}
