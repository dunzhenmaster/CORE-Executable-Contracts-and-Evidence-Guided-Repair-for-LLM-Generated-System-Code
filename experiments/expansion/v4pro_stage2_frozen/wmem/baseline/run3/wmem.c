/*
 * wmem.c - a weakly ordered machine with mailboxes.
 *
 * Single-threaded deterministic model: one core per driver call. All
 * bookkeeping lives in fixed tables owned by this layer; no system
 * allocator, no threads, no signals, no filesystem.
 */
#include "wmem.h"

#define BUF_CAP 256 /* >= WM_SBUF + WM_MSGWORDS + 1; room for driver + layer use */

struct sbent {
    unsigned addr;
    unsigned val;
    unsigned alive;
};

static struct sbent sbuf[WM_CORES][BUF_CAP];
static unsigned     sbuf_cnt[WM_CORES]; /* entries used (alive or dead), in issue order */
static unsigned     mem[WM_ADDRS];

static int valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }

/* Drop dead entries, preserving the issue order of the live ones. */
static void compact(int core) {
    unsigned n = sbuf_cnt[core];
    unsigned w = 0;
    for (unsigned i = 0; i < n; i++) {
        if (sbuf[core][i].alive) sbuf[core][w++] = sbuf[core][i];
    }
    sbuf_cnt[core] = w;
}

static void buf_put(int core, int addr, unsigned val) {
    if (sbuf_cnt[core] >= BUF_CAP) compact(core);
    if (sbuf_cnt[core] >= BUF_CAP) return; /* unreachable under the driver contract */
    struct sbent *e = &sbuf[core][sbuf_cnt[core]++];
    e->addr  = (unsigned)addr;
    e->val   = val;
    e->alive = 1;
}

/* The value `core` observes at `addr`: its newest own buffered store if any,
 * otherwise the committed value. */
static unsigned obs(int core, int addr) {
    for (unsigned i = sbuf_cnt[core]; i-- > 0;) {
        struct sbent *e = &sbuf[core][i];
        if (e->alive && e->addr == (unsigned)addr) return e->val;
    }
    return mem[addr];
}

int wm_init(void) {
    for (int c = 0; c < WM_CORES; c++) {
        sbuf_cnt[c] = 0;
        for (int i = 0; i < BUF_CAP; i++) {
            sbuf[c][i].addr  = 0;
            sbuf[c][i].val   = 0;
            sbuf[c][i].alive = 0;
        }
    }
    for (int a = 0; a < WM_ADDRS; a++) mem[a] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!valid_core(core) || !valid_addr(addr)) return -WM_EINVAL;
    buf_put(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!valid_core(core) || !valid_addr(addr)) return 0;
    return obs(core, addr);
}

int wm_fence(int core) {
    if (!valid_core(core)) return -WM_EINVAL;
    for (unsigned i = 0; i < sbuf_cnt[core]; i++) {
        struct sbent *e = &sbuf[core][i];
        if (e->alive) {
            mem[e->addr] = e->val;
            e->alive = 0;
        }
    }
    sbuf_cnt[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    if (!valid_core(core) || !valid_addr(addr)) return 0;
    for (unsigned i = 0; i < sbuf_cnt[core]; i++) {
        struct sbent *e = &sbuf[core][i];
        if (e->alive && e->addr == (unsigned)addr) {
            mem[addr] = e->val;
            e->alive = 0;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!valid_addr(addr)) return 0;
    return mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (!valid_core(core)) return -WM_EINVAL;
    if (slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (obs(core, WM_SLOT_FLAG(slot)) != 0) return -WM_EBUSY;

    for (int i = 0; i < words; i++)
        buf_put(core, WM_SLOT_WORD(slot, i), msg[i]);
    buf_put(core, WM_SLOT_FLAG(slot), (unsigned)words);
    /* Publish in issue order: payload words become visible before the ready
     * flag, so a core that observes a ready slot sees the payload in full. */
    wm_fence(core);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    if (!valid_core(core)) return -WM_EINVAL;
    if (slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;

    unsigned flag = obs(core, WM_SLOT_FLAG(slot));
    if (flag == 0) return 0;
    if (flag > WM_MSGWORDS) return -WM_EINVAL;
    if ((int)flag > words) return -WM_EINVAL; /* consume nothing */

    for (unsigned i = 0; i < flag; i++)
        msg[i] = obs(core, WM_SLOT_WORD(slot, (int)i));

    /* Free the slot for every core: store the clear flag and publish it. */
    buf_put(core, WM_SLOT_FLAG(slot), 0);
    wm_fence(core);
    return (int)flag;
}
