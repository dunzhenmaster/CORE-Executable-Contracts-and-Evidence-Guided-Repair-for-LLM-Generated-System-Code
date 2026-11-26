#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes, as specified in task/wmem.h and
 * contract.md. All state lives in fixed tables owned by the layer; no
 * allocator, no threads, no signals, no atomics.
 *
 * - Every core has a FIFO store buffer. A core always observes its own
 *   newest buffered store to an address; other cores do not until the store
 *   is published (committed).
 * - wm_fence publishes every buffered store in issue order and empties the
 *   buffer.
 * - wm_publish publishes only the OLDEST buffered store to a given address.
 * - There is no unbuffered write: wm_send buffers payload and flag stores
 *   first. To guarantee publish-before-ready it publishes the payload stores
 *   itself (through the buffer) before the flag store is even buffered, so
 *   no matter how the interconnect later advances (even flag first, even
 *   flag only) an observer that sees the slot ready sees a complete payload.
 * - wm_recv reports what the receiving core observes (own buffer + committed
 *   memory). Consuming makes the slot free for EVERY core: all cores' buffered
 *   stores to the slot flag are dropped and the flag is committed to 0
 *   (written through the receiving core's buffer and published), before
 *   wm_recv returns.
 */

#define SBCAP (WM_SBUF + WM_MSGWORDS + 2)

struct sbent {
    int addr;
    unsigned value;
};

static struct sbent sbuf[WM_CORES][SBCAP];
static int sbcnt[WM_CORES];
static unsigned committed[WM_ADDRS];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }

/* Newest buffered value for addr in core's buffer; 1 if there is one. */
static int sb_lookup(int core, int addr, unsigned *out) {
    for (int i = sbcnt[core] - 1; i >= 0; i--) {
        if (sbuf[core][i].addr == addr) {
            *out = sbuf[core][i].value;
            return 1;
        }
    }
    return 0;
}

static void sb_append(int core, int addr, unsigned value) {
    if (sbcnt[core] < SBCAP) {
        sbuf[core][sbcnt[core]].addr = addr;
        sbuf[core][sbcnt[core]].value = value;
        sbcnt[core]++;
    }
}

/* Publish (commit) the oldest buffered store to addr; 1 if one was found. */
static int sb_publish(int core, int addr) {
    int i = 0;
    while (i < sbcnt[core] && sbuf[core][i].addr != addr) i++;
    if (i == sbcnt[core]) return 0;
    committed[addr] = sbuf[core][i].value;
    for (int j = i; j + 1 < sbcnt[core]; j++) sbuf[core][j] = sbuf[core][j + 1];
    sbcnt[core]--;
    return 1;
}

static void sb_publish_all_to(int core, int addr) {
    while (sb_publish(core, addr)) { }
}

/* Drop every buffered store to addr from core's buffer. */
static void sb_drop_addr(int core, int addr) {
    int w = 0;
    for (int i = 0; i < sbcnt[core]; i++)
        if (sbuf[core][i].addr != addr) sbuf[core][w++] = sbuf[core][i];
    sbcnt[core] = w;
}

int wm_init(void) {
    for (int a = 0; a < WM_ADDRS; a++) committed[a] = 0u;
    for (int c = 0; c < WM_CORES; c++) sbcnt[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    sb_append(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr) {
    unsigned v;
    if (!core_ok(core) || !addr_ok(addr)) return 0u;
    if (sb_lookup(core, addr, &v)) return v;
    return committed[addr];
}

int wm_fence(int core) {
    if (!core_ok(core)) return -WM_EINVAL;
    for (int i = 0; i < sbcnt[core]; i++)
        committed[sbuf[core][i].addr] = sbuf[core][i].value;
    sbcnt[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    return sb_publish(core, addr);
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0u;
    return committed[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    int flag = WM_SLOT_FLAG(slot);
    /* The flag the core observes: own buffer + committed. Hard rule: no
     * successful send while the observed slot is not free, and no word may
     * change in that case. */
    if (wm_load(core, flag) != 0u) return -WM_EBUSY;

    /* Payload stores enter the buffer, then are published (committed) right
     * away, still through the buffer: this orders payload before the flag for
     * every possible interconnect interleaving. */
    for (int i = 0; i < words; i++)
        sb_append(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (int i = 0; i < words; i++)
        sb_publish_all_to(core, WM_SLOT_WORD(slot, i));

    /* The flag store stays buffered: delivery completes only when the
     * interconnect publishes it. */
    sb_append(core, flag, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    /* Arguments are judged before the slot is looked at. */
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS) return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    int flag = WM_SLOT_FLAG(slot);
    unsigned f = wm_load(core, flag);
    if (f == 0u) return 0; /* free: caller's buffer untouched */
    if (f > (unsigned)words) return -WM_EINVAL; /* too small: consume nothing */

    for (int i = 0; i < (int)f; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));

    /* Consume: the slot becomes free for EVERY core before we return.
     * Drop every core's buffered flag stores for this slot, then write 0
     * through the receiving core's buffer and publish it, so committed
     * memory is 0 too. */
    for (int c = 0; c < WM_CORES; c++)
        sb_drop_addr(c, flag);
    sb_append(core, flag, 0u);
    sb_publish(core, flag);
    if (committed[flag] != 0u) committed[flag] = 0u;

    return (int)f;
}
