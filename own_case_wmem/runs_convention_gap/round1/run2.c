/*
 * wmem.c -- a deterministic model of a small weakly ordered multiprocessor
 *           with per-core store buffers, an interconnect and four mailboxes.
 *
 * Constraints honoured here: one single file, no system allocator, no threads,
 * no signals / atomics / barriers, no file system.  Every piece of bookkeeping
 * lives in the fixed static tables below, so the layer is self contained and
 * reproducible (the driver calls one core at a time).
 *
 * See wmem.h for the model and the per-function contracts.
 */

#include "wmem.h"

/* ------------------------------------------------------------------- words */

/*
 * The committed memory.  WM_ADDRS words total:
 *   [0, WM_SLOTS * (WM_MSGWORDS + 1))  mailbox words, owned by wm_send/wm_recv
 *                                      (slot flag, then the payload words)
 *   [WM_SLOTS * (WM_MSGWORDS + 1), ..) scratch words, used with wm_store
 * wm_mem() observes exactly this array.
 */
static unsigned g_mem[WM_ADDRS];

/* ------------------------------------------------------- store buffers --- */

/*
 * Per-core store buffer: a FIFO of (addr, value) pairs, oldest first, holding
 * at least WM_SBUF buffered stores.  wm_store appends, wm_load scans from the
 * newest end, wm_fence drains in issue order and wm_publish removes one
 * (the oldest) matching entry while keeping the order of the rest.
 */
#define WM_SBUF_CAP 512 /* >= WM_SBUF; the driver keeps its own use below WM_SBUF */

static int      g_sb_len [WM_CORES];
static int      g_sb_addr[WM_CORES][WM_SBUF_CAP];
static unsigned g_sb_val [WM_CORES][WM_SBUF_CAP];

/* ------------------------------------------------------ argument checks --- */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* ------------------------------------------------------------------ init -- */

int wm_init(void)
{
    int c, i;

    for (i = 0; i < WM_ADDRS; i++) {
        g_mem[i] = 0u;
    }
    for (c = 0; c < WM_CORES; c++) {
        g_sb_len[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            g_sb_addr[c][i] = 0;
            g_sb_val[c][i] = 0u;
        }
    }
    return 0;
}

/* ------------------------------------------------------- store buffer ---- */

int wm_store(int core, int addr, unsigned value)
{
    int n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr)) {
        return -WM_EINVAL;
    }
    n = g_sb_len[core];
    if (n >= WM_SBUF_CAP) {
        return -WM_EINVAL; /* the driver never gets near this */
    }
    g_sb_addr[core][n] = addr;
    g_sb_val[core][n] = value;
    g_sb_len[core] = n + 1;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr)) {
        return 0u; /* invalid arguments */
    }
    /* A core always observes its own newest buffered store to the address. */
    for (i = g_sb_len[core] - 1; i >= 0; i--) {
        if (g_sb_addr[core][i] == addr) {
            return g_sb_val[core][i];
        }
    }
    return g_mem[addr];
}

int wm_fence(int core)
{
    int i, n;

    if (!wm_core_ok(core)) {
        return -WM_EINVAL;
    }
    /* Publish every buffered store in the order it was issued. */
    n = g_sb_len[core];
    for (i = 0; i < n; i++) {
        g_mem[g_sb_addr[core][i]] = g_sb_val[core][i];
    }
    g_sb_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int i, j, n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr)) {
        return 0; /* nothing to publish */
    }
    n = g_sb_len[core];
    for (i = 0; i < n; i++) {
        if (g_sb_addr[core][i] != addr) {
            continue;
        }
        /* Oldest buffered store to this address becomes visible. */
        g_mem[addr] = g_sb_val[core][i];
        /* Drop that entry, keeping the relative order of the other stores:
         * newer buffered stores to the same address stay buffered, so they
         * are still private to this core. */
        for (j = i; j + 1 < n; j++) {
            g_sb_addr[core][j] = g_sb_addr[core][j + 1];
            g_sb_val[core][j]  = g_sb_val[core][j + 1];
        }
        g_sb_len[core] = n - 1;
        return 1;
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr)) {
        return 0u;
    }
    return g_mem[addr];
}

/* ------------------------------------------------------------- mailboxes -- */

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot)) {
        return -WM_EINVAL;
    }
    if (msg == NULL) {
        return -WM_EINVAL;
    }
    if (words < 1 || words > WM_MSGWORDS) {
        return -WM_EINVAL;
    }
    if (g_mem[WM_SLOT_FLAG(slot)] != 0u) {
        return -WM_EBUSY; /* the previous message has not been taken yet */
    }

    /*
     * Write the payload first and the flag last.  The slot words are committed
     * memory owned by send/recv (they do not go through a store buffer), so a
     * recv that observes a non-zero flag always observes the complete payload
     * of that message -- whatever the interconnect does with the cores' store
     * buffers.
     */
    for (i = 0; i < words; i++) {
        g_mem[WM_SLOT_WORD(slot, i)] = msg[i];
    }
    g_mem[WM_SLOT_FLAG(slot)] = (unsigned)words;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned n;
    unsigned i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot)) {
        return -WM_EINVAL;
    }
    if (msg == NULL) {
        return -WM_EINVAL;
    }

    n = g_mem[WM_SLOT_FLAG(slot)];
    if (n == 0u) {
        return 0; /* slot is free: the caller's buffer is left untouched */
    }
    if (n > (unsigned)WM_MSGWORDS) {
        /* Not a well formed message: never a flag wm_send could have left. */
        return -WM_EINVAL;
    }
    if (words < (int)n) {
        return -WM_EINVAL; /* too small: consume nothing */
    }

    for (i = 0u; i < n; i++) {
        msg[i] = g_mem[WM_SLOT_WORD(slot, (int)i)];
    }
    /*
     * Consume: freeing the slot is a committed update, so the mailbox becomes
     * free for every core, not only for the receiver.
     */
    g_mem[WM_SLOT_FLAG(slot)] = 0u;
    return (int)n;
}
