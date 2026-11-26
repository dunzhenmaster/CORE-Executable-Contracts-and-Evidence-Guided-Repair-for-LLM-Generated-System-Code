/*
 * wmem.c - a deterministic model of a weakly ordered machine with mailboxes.
 *
 * Every write a core makes goes through that core's store buffer and reaches the
 * machine's committed words only when it is published (wm_fence publishes in
 * issue order, wm_publish publishes one address at a time).  The mailbox
 * protocol below is arranged so that a message's payload words are committed
 * before the readiness flag is even placed in a store buffer: whichever way the
 * interconnect interleaves publications, a core that observes a ready slot
 * observes the whole payload that was sent.
 *
 * All bookkeeping lives in the fixed tables below: no allocator, no threads, no
 * signals, no atomics, no file system.
 */

#include "wmem.h"

/* Room for the driver's own stores (kept below WM_SBUF) plus the layer's
 * mailbox traffic.  Always >= WM_SBUF. */
#define WM_BUF_CAP 256

typedef struct {
    int      addr;
    unsigned value;
} wm_ent;

static unsigned  wm_words[WM_ADDRS];                 /* committed machine words */
static wm_ent    wm_sbuf[WM_CORES][WM_BUF_CAP];      /* per core store buffer   */
static int       wm_sbuf_n[WM_CORES];                /* buffered stores / core  */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Drop the buffered entry at idx, keeping the remaining entries in issue
 * order (index 0 is the oldest). */
static void wm_sbuf_drop(int core, int idx) {
    int i, n = wm_sbuf_n[core];
    for (i = idx; i + 1 < n; i++) wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_sbuf_n[core] = n - 1;
}

/* Make the entry at idx visible to every core and retire it. */
static void wm_sbuf_commit(int core, int idx) {
    wm_words[wm_sbuf[core][idx].addr] = wm_sbuf[core][idx].value;
    wm_sbuf_drop(core, idx);
}

/* Value `core` observes at `addr`: its own newest buffered store to that
 * address, otherwise the committed value. */
static unsigned wm_observe(int core, int addr) {
    int i;
    for (i = wm_sbuf_n[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr) return wm_sbuf[core][i].value;
    return wm_words[addr];
}

/* Let the interconnect drain everything `core` has buffered for `addr`.  Only
 * addresses the mailbox protocol owns are ever passed here, so the driver's own
 * buffered stores are left alone. */
static void wm_drain(int core, int addr) {
    while (wm_publish(core, addr)) { /* publishes oldest first */ }
}

int wm_init(void) {
    int c, a;
    for (a = 0; a < WM_ADDRS; a++) wm_words[a] = 0u;
    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_n[c] = 0;
        for (a = 0; a < WM_BUF_CAP; a++) {
            wm_sbuf[c][a].addr = 0;
            wm_sbuf[c][a].value = 0u;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return -WM_EINVAL;
    /* Unreachable with the documented driver; keep the layer live anyway. */
    if (wm_sbuf_n[core] == WM_BUF_CAP) wm_sbuf_commit(core, 0);
    wm_sbuf[core][wm_sbuf_n[core]].addr  = addr;
    wm_sbuf[core][wm_sbuf_n[core]].value = value;
    wm_sbuf_n[core]++;
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core) {
    int i;
    if (!wm_core_ok(core)) return -WM_EINVAL;
    for (i = 0; i < wm_sbuf_n[core]; i++)
        wm_words[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i;
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    for (i = 0; i < wm_sbuf_n[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {   /* oldest store to that address */
            wm_sbuf_commit(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr)) return 0u;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot)) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;

    /* A message nothing has taken yet keeps the slot busy. */
    if (wm_observe(core, WM_SLOT_FLAG(slot)) != 0u) return -WM_EBUSY;

    /* Payload first: buffer it, then let it reach the committed words.  The
     * readiness flag is not written until every payload word is committed, so
     * no interleaving of publications can expose the flag too early. */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (i = 0; i < words; i++)
        wm_drain(core, WM_SLOT_WORD(slot, i));

    /* Readiness last: the length of the message, published so that the other
     * cores can take the message even before they observe anything else. */
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    wm_drain(core, WM_SLOT_FLAG(slot));
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    unsigned flag;
    int i, n;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot)) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;

    flag = wm_observe(core, WM_SLOT_FLAG(slot));
    if (flag == 0u) return 0;                    /* free: nothing is consumed */

    n = (int)flag;
    if (n > WM_MSGWORDS) n = WM_MSGWORDS;        /* defensive */
    if (words < n) return -WM_EINVAL;            /* too small: consume nothing */

    /* The slot's words in memory are the message: report exactly what this core
     * observes in them. */
    for (i = 0; i < n; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: clear the flag and publish the clear, so the slot is free for
     * every core and the message can never be taken twice. */
    wm_store(core, WM_SLOT_FLAG(slot), 0u);
    wm_drain(core, WM_SLOT_FLAG(slot));
    return n;
}
