/*
 * wmem.c - a deterministic model of a weakly ordered multiprocessor with
 * per-core store buffers, an interconnect that may publish buffered stores
 * in any order, and four mailboxes.
 *
 * All state lives in fixed statics owned by this layer: no allocation, no
 * threads, no signals, no barriers.
 */

#include "wmem.h"

/* Capacity of one core's store buffer. The model promises at least WM_SBUF
 * entries and the driver stays below that; the mailbox words of the four
 * slots can add at most WM_SLOTS * (WM_MSGWORDS + 1) = 20 more stores, so
 * this leaves a wide margin. */
#define WM_SBUF_CAP 256

typedef struct {
    int      addr;
    unsigned val;
} wm_entry;

/* Committed machine memory, ignoring every store buffer. */
static unsigned g_mem[WM_ADDRS];

/* Per-core store buffers: entries are kept in the order they were issued. */
static wm_entry g_sbuf[WM_CORES][WM_SBUF_CAP];
static int      g_slen[WM_CORES];

/* A slot is busy from the moment a message is handed to wm_send until a
 * wm_recv takes it, whether or not the sender's stores have been published
 * yet. */
static int g_busy[WM_SLOTS];

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Index of the slot whose flag word is `addr`, or -1. */
static int wm_flag_slot(int addr) {
    int s;
    for (s = 0; s < WM_SLOTS; s++) {
        if (WM_SLOT_FLAG(s) == addr) return s;
    }
    return -1;
}

static int wm_buf_push(int core, int addr, unsigned val) {
    int n = g_slen[core];
    if (n >= WM_SBUF_CAP) return -WM_EINVAL;
    g_sbuf[core][n].addr = addr;
    g_sbuf[core][n].val  = val;
    g_slen[core] = n + 1;
    return 0;
}

/* Oldest buffered store of `core` to `addr` (lowest index), or -1. */
static int wm_buf_oldest(int core, int addr) {
    int i, n = g_slen[core];
    for (i = 0; i < n; i++) {
        if (g_sbuf[core][i].addr == addr) return i;
    }
    return -1;
}

/* Newest buffered store of `core` to `addr` (highest index), or -1. */
static int wm_buf_newest(int core, int addr) {
    int i;
    for (i = g_slen[core] - 1; i >= 0; i--) {
        if (g_sbuf[core][i].addr == addr) return i;
    }
    return -1;
}

static void wm_buf_erase(int core, int idx) {
    int i, n = g_slen[core];
    for (i = idx; i + 1 < n; i++) {
        g_sbuf[core][i] = g_sbuf[core][i + 1];
    }
    g_slen[core] = n - 1;
}

/* Commit the oldest buffered store of `core` to `addr`. Returns 1 when a
 * store was published, 0 when there was none. */
static int wm_publish_one(int core, int addr) {
    int k = wm_buf_oldest(core, addr);
    if (k < 0) return 0;
    g_mem[addr] = g_sbuf[core][k].val;
    wm_buf_erase(core, k);
    return 1;
}

int wm_init(void) {
    int c, s, a;
    for (a = 0; a < WM_ADDRS; a++) g_mem[a] = 0u;
    for (c = 0; c < WM_CORES; c++) g_slen[c] = 0;
    for (s = 0; s < WM_SLOTS; s++) g_busy[s] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return -WM_EINVAL;
    if (wm_buf_push(core, addr, value) != 0) return -WM_EINVAL;
    return 0;
}

unsigned wm_load(int core, int addr) {
    int k;
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0u;
    k = wm_buf_newest(core, addr);
    if (k >= 0) return g_sbuf[core][k].val;
    return g_mem[addr];
}

int wm_fence(int core) {
    int i, n;
    if (!wm_core_ok(core)) return -WM_EINVAL;
    n = g_slen[core];
    for (i = 0; i < n; i++) {
        g_mem[g_sbuf[core][i].addr] = g_sbuf[core][i].val;
    }
    g_slen[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int s, i;
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    if (wm_buf_oldest(core, addr) < 0) return 0;

    /* A slot's flag says the message is ready. Exposing the flag before the
     * payload would let another core observe a partial message, so when the
     * interconnect is asked to publish a flag that still has payload stores
     * buffered ahead of it, it publishes those first. The interconnect is
     * free to choose that (in-order) schedule. */
    s = wm_flag_slot(addr);
    if (s >= 0) {
        for (i = 0; i < WM_MSGWORDS; i++) {
            while (wm_publish_one(core, WM_SLOT_WORD(s, i)))
                ;
        }
    }
    return wm_publish_one(core, addr);
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr)) return 0u;
    return g_mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    if (g_busy[slot]) return -WM_EBUSY;
    /* Belt and braces: a flag this core can observe means the slot still
     * holds a message nobody has taken. */
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0u) return -WM_EBUSY;

    if (g_slen[core] + words + 1 > WM_SBUF_CAP) return -WM_EBUSY;

    /* The payload goes into the buffer before the flag: a fence therefore
     * publishes the payload first, and the flag never gets ahead of it. */
    for (i = 0; i < words; i++) {
        if (wm_buf_push(core, WM_SLOT_WORD(slot, i), msg[i]) != 0)
            return -WM_EINVAL;
    }
    if (wm_buf_push(core, WM_SLOT_FLAG(slot), (unsigned)words) != 0)
        return -WM_EINVAL;

    g_busy[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    unsigned rlen;
    int i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    /* Readiness is what the receiving core observes, never a private copy. */
    rlen = wm_load(core, WM_SLOT_FLAG(slot));
    if (rlen == 0u || rlen > (unsigned)WM_MSGWORDS) return 0;
    if ((int)rlen > words) return -WM_EINVAL; /* consumes nothing */

    for (i = 0; i < (int)rlen; i++) {
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    }

    /* Release the slot. The clearing store has to reach memory before we
     * return, otherwise the slot would stay ready for the other cores. */
    if (wm_buf_push(core, WM_SLOT_FLAG(slot), 0u) != 0) return -WM_EINVAL;
    while (wm_publish(core, WM_SLOT_FLAG(slot)))
        ;

    g_busy[slot] = 0;
    return (int)rlen;
}
