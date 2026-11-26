#include "wmem.h"

/*
 * wmem.c - a weakly ordered machine with mailboxes.
 *
 * State: one array of committed words (the driver's observation port) and
 * one FIFO store buffer per core.  All bookkeeping lives in fixed tables;
 * no system allocator, threads, signals, atomics or barriers are used.
 */

static unsigned g_mem[WM_ADDRS];

struct sb_entry {
    int addr;
    unsigned value;
};

static struct sb_entry g_sb[WM_CORES][WM_SBUF];
static int g_sb_count[WM_CORES];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }

/* What `core` observes at `addr`: its newest buffered store to that address,
 * or the committed word when it has none buffered. */
static unsigned observe(int core, int addr) {
    int i;
    for (i = g_sb_count[core] - 1; i >= 0; i--) {
        if (g_sb[core][i].addr == addr) return g_sb[core][i].value;
    }
    return g_mem[addr];
}

/* Commit (publish) buffer entry `idx` of `core` and remove it from the FIFO. */
static void publish_entry(int core, int idx) {
    int i;
    g_mem[g_sb[core][idx].addr] = g_sb[core][idx].value;
    for (i = idx; i + 1 < g_sb_count[core]; i++)
        g_sb[core][i] = g_sb[core][i + 1];
    g_sb_count[core]--;
}

int wm_init(void) {
    int a, c;
    for (a = 0; a < WM_ADDRS; a++) g_mem[a] = 0u;
    for (c = 0; c < WM_CORES; c++) g_sb_count[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    int n;
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    /* The driver keeps its own use below WM_SBUF.  If the buffer is ever
     * full, the interconnect advances the oldest store to make room. */
    if (g_sb_count[core] == WM_SBUF) publish_entry(core, 0);
    n = g_sb_count[core];
    g_sb[core][n].addr = addr;
    g_sb[core][n].value = value;
    g_sb_count[core] = n + 1;
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!core_ok(core) || !addr_ok(addr)) return 0u;
    return observe(core, addr);
}

int wm_fence(int core) {
    int i;
    if (!core_ok(core)) return -WM_EINVAL;
    for (i = 0; i < g_sb_count[core]; i++)
        g_mem[g_sb[core][i].addr] = g_sb[core][i].value;
    g_sb_count[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i;
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    for (i = 0; i < g_sb_count[core]; i++) {
        if (g_sb[core][i].addr == addr) {
            publish_entry(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0u;
    return g_mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    /* A slot whose flag this core observes non-zero must not be reused. */
    if (observe(core, WM_SLOT_FLAG(slot)) != 0u) return -WM_EBUSY;
    /* Payload stores first, then a fence between them and the flag store:
     * the payload becomes visible to every other core before the ready flag
     * can possibly be published, so whoever observes the slot ready always
     * observes the full payload. */
    for (i = 0; i < words; i++)
        (void)wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    (void)wm_fence(core);
    /* The ready flag itself stays buffered: only a publish of that store
     * makes the message visible to the other cores. */
    (void)wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i, count;
    unsigned fl;
    int flag_addr;
    /* Arguments are judged before the slot is looked at. */
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    flag_addr = WM_SLOT_FLAG(slot);
    fl = observe(core, flag_addr);
    if (fl == 0u) return 0;               /* free: caller's buffer untouched */
    if (fl > (unsigned)WM_MSGWORDS) return -WM_EINVAL;  /* not a well-formed flag */
    count = (int)fl;
    if (count > words) return -WM_EINVAL; /* buffer too small: consume nothing */
    /* The words in the slot are the message itself: deliver what this core
     * observes there, keeping no private copy of a pending message. */
    for (i = 0; i < count; i++) msg[i] = observe(core, WM_SLOT_WORD(slot, i));
    /* Consume: write the clear through this core's buffer and fence it, so
     * the slot is free for every core - the unfenced sender included. */
    (void)wm_store(core, flag_addr, 0u);
    (void)wm_fence(core);
    return count;
}
