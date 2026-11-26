#include "wmem.h"

/*
 * wmem.c - a weakly ordered machine with mailboxes.
 *
 * Everything lives in fixed static tables: the committed word array, and one
 * ordered store buffer per core.  A buffered store is a (addr, value) pair kept
 * in issue order; the buffer is a FIFO, so
 *
 *   - wm_load     scans the buffer backwards (newest first) and falls back to
 *                 the committed word,
 *   - wm_fence    drains the whole buffer in issue order into memory,
 *   - wm_publish  pops the *oldest* buffered store for one address only.
 *
 * The mailboxes need ordering: a receiver must never see the readiness flag
 * (the message length) before the payload words it describes.  The interconnect
 * (wm_publish) is free to expose a core's buffered stores in any address order,
 * so the only way to make several writes visible in a chosen order is to place
 * them in the buffer in that order and then fence - wm_fence publishes in issue
 * order.  wm_send therefore issues the payload words first, then the flag, and
 * fences; wm_recv issues the "free" store for the flag and fences as well, so
 * the slot becomes free for every core, not just for the caller.  After either
 * call no mailbox word is left buffered, so a later wm_publish can never expose
 * a half-written slot, and the flag a core observes is always the committed one.
 */

/* Capacity of one core's store buffer.  Must be at least WM_SBUF; the slack
 * above WM_SBUF covers the layer's own mailbox stores (up to WM_MSGWORDS + 1
 * per wm_send), which share the core's buffer with the driver's scratch stores. */
#define WM_BUF_CAP 256

typedef struct {
    int addr;
    unsigned value;
} wm_entry;

static unsigned wm_word[WM_ADDRS];                 /* committed memory */
static wm_entry wm_sbuf[WM_CORES][WM_BUF_CAP];     /* per-core store buffers, in issue order */
static int wm_sbuf_n[WM_CORES];                    /* buffered store count per core */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Drop buffered store `idx` of `core`, keeping the remaining order. */
static void wm_sbuf_drop(int core, int idx) {
    for (int i = idx; i + 1 < wm_sbuf_n[core]; i++)
        wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_sbuf_n[core] -= 1;
}

int wm_init(void) {
    for (int a = 0; a < WM_ADDRS; a++)
        wm_word[a] = 0;
    for (int c = 0; c < WM_CORES; c++) {
        wm_sbuf_n[c] = 0;
        for (int i = 0; i < WM_BUF_CAP; i++) {
            wm_sbuf[c][i].addr = 0;
            wm_sbuf[c][i].value = 0;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;

    if (wm_sbuf_n[core] >= WM_BUF_CAP) {
        /* Unreachable in practice.  Squash instead of overflowing: drop the
         * oldest pending store to this address (there are only WM_ADDRS
         * distinct addresses, so such an entry always exists). */
        for (int i = 0; i < wm_sbuf_n[core]; i++) {
            if (wm_sbuf[core][i].addr == addr) {
                wm_sbuf_drop(core, i);
                break;
            }
        }
    }

    int n = wm_sbuf_n[core];
    wm_sbuf[core][n].addr = addr;
    wm_sbuf[core][n].value = value;
    wm_sbuf_n[core] = n + 1;
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;

    /* Store-to-load forwarding: the core's own newest buffered store wins. */
    for (int i = wm_sbuf_n[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;

    return wm_word[addr];
}

int wm_fence(int core) {
    if (!wm_core_ok(core))
        return -WM_EINVAL;

    /* Publish every buffered store, in the order the core issued them. */
    for (int i = 0; i < wm_sbuf_n[core]; i++)
        wm_word[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;

    /* The interconnect takes the core's oldest buffered store to `addr`; other
     * addresses keep their place, so stores to different addresses may become
     * visible in any order. */
    for (int i = 0; i < wm_sbuf_n[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_word[addr] = wm_sbuf[core][i].value;
            wm_sbuf_drop(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr))
        return 0;
    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    int flag = WM_SLOT_FLAG(slot);

    /* A message that has not been taken yet still occupies the slot. */
    if (wm_load(core, flag) != 0)
        return -WM_EBUSY;

    /* Arrange the buffer: payload first, flag last, then fence.  The fence
     * publishes in issue order, so the flag cannot reach memory (and thus
     * another core) before the payload words it describes; the interconnect's
     * unordered wm_publish path has nothing buffered left to expose.  The
     * message is handed over - and the slot marked busy - when wm_send returns. */
    for (int i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_store(core, flag, (unsigned)words);
    wm_fence(core);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    int flag = WM_SLOT_FLAG(slot);

    /* What the receiving core observes in the slot: its own buffer first, then
     * committed memory.  No private copy of the message exists. */
    unsigned len = wm_load(core, flag);
    if (len == 0)
        return 0;                       /* free: caller's buffer untouched */
    if (len > (unsigned)WM_MSGWORDS)
        return 0;                       /* not a well formed message header */
    if ((int)len > words)
        return -WM_EINVAL;              /* too small: consume nothing */

    for (int i = 0; i < (int)len; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));

    /* Consume: clearing the flag frees the slot, and the fence is what makes
     * that free state visible to every core rather than only to the caller. */
    wm_store(core, flag, 0);
    wm_fence(core);
    return (int)len;
}
