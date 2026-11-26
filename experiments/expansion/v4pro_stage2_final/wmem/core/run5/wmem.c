#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes, deterministic single-threaded model.
 *
 * All bookkeeping lives in fixed tables owned by this module: no allocator,
 * no threads, no signals, no filesystem access.
 *
 * Store buffers: per-core FIFO. wm_store appends. wm_load observes the
 * newest buffered store to the address (store-to-load forwarding) or the
 * committed value. wm_fence publishes every buffered store in issue order.
 * wm_publish is the interconnect: it publishes the oldest buffered store to
 * the given address, or nothing (returns 0) - it never reports errors.
 *
 * Mailbox ordering guarantees:
 *  - publish-before-ready: wm_send buffers the payload words first and the
 *    ready flag last. The interconnect must never expose a ready flag before
 *    the payload it announces, so when wm_publish is asked to publish a
 *    mailbox FLAG word it first commits every buffered store to that slot's
 *    payload words. A fence drains in issue order, which already puts the
 *    payload before the flag.
 *  - clear-before-reuse: wm_recv consumes by draining every buffered store to
 *    the slot's flag word, then buffering and publishing a 0, so the slot is
 *    free for every core once wm_recv returns.
 */

#define SBUF_CAP 128 /* per core; the driver keeps its use below WM_SBUF (64) */

typedef struct {
    int addr;
    unsigned value;
} SEntry;

static unsigned mem[WM_ADDRS];
static SEntry sbuf[WM_CORES][SBUF_CAP];
static int sbuflen[WM_CORES];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }

/* Index of the oldest buffered store to addr, or -1. */
static int find_oldest(int core, int addr) {
    int i;
    for (i = 0; i < sbuflen[core]; i++)
        if (sbuf[core][i].addr == addr) return i;
    return -1;
}

static void remove_at(int core, int idx) {
    int i;
    for (i = idx; i + 1 < sbuflen[core]; i++)
        sbuf[core][i] = sbuf[core][i + 1];
    sbuflen[core]--;
}

static int is_flag_addr(int addr) {
    return addr >= 0 && addr < WM_SLOTS * (WM_MSGWORDS + 1) &&
           (addr % (WM_MSGWORDS + 1)) == 0;
}

/* A message is still in flight on `slot` if any core has a buffered
 * (unpublished) store to the slot's flag word. */
static int slot_pending(int slot) {
    int flag_addr = WM_SLOT_FLAG(slot);
    int c, i;
    for (c = 0; c < WM_CORES; c++)
        for (i = 0; i < sbuflen[c]; i++)
            if (sbuf[c][i].addr == flag_addr) return 1;
    return 0;
}

int wm_init(void) {
    int i;
    for (i = 0; i < WM_ADDRS; i++) mem[i] = 0u;
    for (i = 0; i < WM_CORES; i++) sbuflen[i] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    if (sbuflen[core] >= SBUF_CAP) remove_at(core, 0); /* cannot happen: driver contract */
    sbuf[core][sbuflen[core]].addr = addr;
    sbuf[core][sbuflen[core]].value = value;
    sbuflen[core]++;
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;
    if (!core_ok(core) || !addr_ok(addr)) return 0u;
    for (i = sbuflen[core] - 1; i >= 0; i--)
        if (sbuf[core][i].addr == addr) return sbuf[core][i].value;
    return mem[addr];
}

int wm_fence(int core) {
    if (!core_ok(core)) return -WM_EINVAL;
    while (sbuflen[core] > 0) {
        mem[sbuf[core][0].addr] = sbuf[core][0].value;
        remove_at(core, 0);
    }
    return 0;
}

int wm_publish(int core, int addr) {
    int idx, i, p;
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    if (find_oldest(core, addr) < 0) return 0;
    if (is_flag_addr(addr)) {
        /* Never expose a ready flag before its payload: commit every
         * buffered store to this slot's payload words first. */
        for (i = 1; i <= WM_MSGWORDS; i++) {
            p = addr + i;
            if (p >= WM_ADDRS) break;
            while ((idx = find_oldest(core, p)) >= 0) {
                mem[p] = sbuf[core][idx].value;
                remove_at(core, idx);
            }
        }
    }
    idx = find_oldest(core, addr);
    if (idx < 0) return 0; /* unreachable: checked above */
    mem[addr] = sbuf[core][idx].value;
    remove_at(core, idx);
    return 1;
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0u;
    return mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i, flag_addr;
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    flag_addr = WM_SLOT_FLAG(slot);
    if (wm_load(core, flag_addr) != 0u) return -WM_EBUSY; /* change nothing */
    if (slot_pending(slot)) return -WM_EBUSY; /* a message is still in flight somewhere */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_store(core, flag_addr, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i, flag_addr, count;
    unsigned observed;
    /* Arguments are judged before the slot is looked at. */
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    flag_addr = WM_SLOT_FLAG(slot);
    observed = wm_load(core, flag_addr);
    if (observed == 0u) return 0; /* free: caller's buffer untouched */
    count = (int)observed;
    if (count > words) return -WM_EINVAL; /* consume nothing */
    for (i = 0; i < count; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    /* Consume: drain every buffered store to the flag word, then publish a 0
     * so the slot is free for every core, not only for the caller. */
    while (wm_publish(core, flag_addr)) { /* publishes all buffered flag stores */ }
    wm_store(core, flag_addr, 0u);
    wm_publish(core, flag_addr);
    return count;
}
