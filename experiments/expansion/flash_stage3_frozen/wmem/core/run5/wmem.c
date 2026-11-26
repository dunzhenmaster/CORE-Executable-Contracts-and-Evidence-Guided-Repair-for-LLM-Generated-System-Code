/*
 * wmem.c - a deterministically driven weakly ordered machine with mailboxes.
 *
 * The machine state is fixed and private to this module: WM_ADDRS committed
 * words, one FIFO store buffer per core, and the mailbox words that live in the
 * same word array.  There is no unbuffered store: wm_store always appends to the
 * issuing core's buffer, a core observes its own newest buffered store (store to
 * load forwarding), and a buffered store becomes visible to the other cores only
 * once it is published (by wm_fence, or one store at a time by wm_publish).
 *
 * Ordering rules implemented here:
 *  - wm_send commits the payload words to the committed memory *before* it
 *    buffers the readiness flag.  So however the interconnect later advances
 *    (it may publish the flag first, payload words return "nothing to publish"),
 *    a core that observes the slot ready also observes the complete payload.
 *    The flag is left buffered, so no other core sees the slot ready until the
 *    driver publishes it.
 *  - wm_recv copies what the receiving core observes, then clears the flag and
 *    publishes that clear through the receiver's buffer, so the slot is free
 *    for every core (including a sender that never fenced) as soon as wm_recv
 *    returns.
 */

#include "wmem.h"

#include <string.h>

/* Every core buffers at least WM_SBUF entries; give ourselves head-room so the
 * layer's own stores (payload + flag) never overflow the driver's allowance. */
#define WM_BUF_CAP (WM_SBUF * 4)

typedef struct {
    int addr;
    unsigned value;
} wm_sbuf_ent;

static unsigned wm_words[WM_ADDRS];
static wm_sbuf_ent wm_sbuf[WM_CORES][WM_BUF_CAP];
static int wm_sbuf_len[WM_CORES];

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Publish every buffered store of `core`, in the order they were issued. */
static void wm_sbuf_drain(int core) {
    int n = wm_sbuf_len[core];
    for (int i = 0; i < n; i++)
        wm_words[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_len[core] = 0;
}

/* Append one store to `core`'s buffer.  Only fails if the fixed table is full,
 * which the driver keeps from happening; draining keeps us safe regardless. */
static int wm_sbuf_push(int core, int addr, unsigned value) {
    if (wm_sbuf_len[core] >= WM_BUF_CAP) {
        wm_sbuf_drain(core);
    }
    if (wm_sbuf_len[core] >= WM_BUF_CAP) {
        return -WM_EINVAL;
    }
    wm_sbuf[core][wm_sbuf_len[core]].addr = addr;
    wm_sbuf[core][wm_sbuf_len[core]].value = value;
    wm_sbuf_len[core]++;
    return 0;
}

/* What `core` observes at `addr`: its newest buffered store to that address,
 * otherwise the committed value. */
static unsigned wm_sbuf_observe(int core, int addr) {
    for (int i = wm_sbuf_len[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    }
    return wm_words[addr];
}

/* Publish `core`'s oldest buffered store to `addr`.  Returns 1 if one was
 * published, 0 otherwise. */
static int wm_sbuf_publish(int core, int addr) {
    int n = wm_sbuf_len[core];
    for (int i = 0; i < n; i++) {
        if (wm_sbuf[core][i].addr != addr)
            continue;
        wm_words[addr] = wm_sbuf[core][i].value;
        for (int j = i; j + 1 < n; j++)
            wm_sbuf[core][j] = wm_sbuf[core][j + 1];
        wm_sbuf_len[core] = n - 1;
        return 1;
    }
    return 0;
}

int wm_init(void) {
    memset(wm_words, 0, sizeof wm_words);
    memset(wm_sbuf, 0, sizeof wm_sbuf);
    memset(wm_sbuf_len, 0, sizeof wm_sbuf_len);
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    return wm_sbuf_push(core, addr, value);
}

unsigned wm_load(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0u;
    return wm_sbuf_observe(core, addr);
}

int wm_fence(int core) {
    if (!wm_core_ok(core))
        return -WM_EINVAL;
    wm_sbuf_drain(core);
    return 0;
}

int wm_publish(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    return wm_sbuf_publish(core, addr);
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    /* Arguments first: nothing is touched on a bad call. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    int flag_addr = WM_SLOT_FLAG(slot);

    /* A readiness value the sender observes (own buffer or committed memory)
     * means the previous message has not been taken: report busy and change
     * nothing at all. */
    if (wm_sbuf_observe(core, flag_addr) != 0u)
        return -WM_EBUSY;

    /* Buffer the payload words, then commit them to memory, while the flag is
     * still zero/free.  The payload therefore precedes the readiness flag for
     * every observer, however the interconnect interleaves publications. */
    for (int i = 0; i < words; i++) {
        if (wm_sbuf_push(core, WM_SLOT_WORD(slot, i), msg[i]) != 0)
            return -WM_EINVAL;
    }
    for (int i = 0; i < words; i++) {
        while (wm_sbuf_publish(core, WM_SLOT_WORD(slot, i)))
            ;
    }

    /* Now the flag: it stays buffered, so the slot is ready for another core
     * only once the driver publishes it. */
    if (wm_sbuf_push(core, flag_addr, (unsigned)words) != 0)
        return -WM_EINVAL;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    /* Arguments are judged before the slot is looked at, even when the slot is
     * free. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    int flag_addr = WM_SLOT_FLAG(slot);

    /* The slot's words *are* the message: look at what this core observes. */
    unsigned flag = wm_sbuf_observe(core, flag_addr);
    if (flag == 0u)
        return 0; /* free slot: the caller's buffer stays untouched */

    if (flag > (unsigned)WM_MSGWORDS)
        return -WM_EINVAL; /* defensive: malformed readiness value */
    if (flag > (unsigned)words)
        return -WM_EINVAL; /* caller's buffer too small: consume nothing */

    int len = (int)flag;
    for (int i = 0; i < len; i++)
        msg[i] = wm_sbuf_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: clear the flag and publish the clear (and anything older for
     * that address) so the slot is free for every core, right now.  A sender
     * that never fenced will then observe a free slot and may send again. */
    if (wm_sbuf_push(core, flag_addr, 0u) != 0)
        return -WM_EINVAL;
    while (wm_sbuf_publish(core, flag_addr))
        ;

    return len;
}
