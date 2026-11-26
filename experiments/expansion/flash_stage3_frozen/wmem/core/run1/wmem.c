/*
 * wmem.c - weakly ordered machine with mailboxes.
 *
 * Model recap (see wmem.h / contract.md):
 *   - every write goes through the issuing core's FIFO store buffer;
 *   - a core sees its own newest buffered store to an address (store-to-load
 *     forwarding), other cores only see committed words;
 *   - wm_fence publishes the whole buffer in issue order, wm_publish publishes
 *     the oldest buffered store to one address (order across addresses is not
 *     guaranteed).
 *
 * Consequently the only way a core can order two of its own stores with
 * respect to other cores' observations is to fence between them.  wm_send and
 * wm_recv use that primitive to honour the two ordering guarantees:
 *
 *   publish-before-ready : payload stores, then a fence, then the ready flag.
 *                          Once any other core can observe the flag set, the
 *                          payload is already committed, whatever the
 *                          interconnect publishes afterwards.
 *   clear-before-reuse   : wm_recv buffers the "free" flag and fences, so the
 *                          cleared flag is committed memory and every core -
 *                          including a sender that never fenced - observes the
 *                          slot free again.
 *
 * Nothing is written around the store buffer and no private copy of a message
 * is kept: wm_recv reports what the receiving core observes in the slot's
 * words.
 */

#include "wmem.h"

#define WM_SBUF_MAX (WM_SBUF * 8) /* comfortably above what the driver buffers */

typedef struct {
    int      addr;
    unsigned value;
} wm_stored_t;

static unsigned    wm_word[WM_ADDRS];            /* committed memory */
static wm_stored_t wm_sb[WM_CORES][WM_SBUF_MAX]; /* per-core store buffers */
static int         wm_sbn[WM_CORES];             /* buffered store count */

/* 1 while the slot holds a message nobody has taken yet.  A send in that state
 * is busy even if the commit point still shows the slot free (the previous
 * message may still be sitting in some core's buffer). */
static unsigned char wm_held[WM_SLOTS];

static int wm_ok_core(int core) { return core >= 0 && core < WM_CORES; }
static int wm_ok_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_ok_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* What `core` observes at `addr`: its newest buffered store, else committed. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_sbn[core] - 1; i >= 0; --i) {
        if (wm_sb[core][i].addr == addr)
            return wm_sb[core][i].value;
    }
    return wm_word[addr];
}

/* Append a store to `core`'s buffer.  Returns 0, or -1 when the fixed buffer is
 * exhausted (the driver keeps its own use below WM_SBUF, so this is a guard
 * only). */
static int wm_push(int core, int addr, unsigned value)
{
    if (wm_sbn[core] >= WM_SBUF_MAX)
        return -1;
    wm_sb[core][wm_sbn[core]].addr = addr;
    wm_sb[core][wm_sbn[core]].value = value;
    wm_sbn[core]++;
    return 0;
}

/* Drop buffer entry `idx`, keeping the issue order of the rest. */
static void wm_drop(int core, int idx)
{
    int i;

    for (i = idx; i + 1 < wm_sbn[core]; ++i)
        wm_sb[core][i] = wm_sb[core][i + 1];
    wm_sbn[core]--;
}

/* Publish every buffered store of `core`, oldest first, then empty the buffer. */
static void wm_drain(int core)
{
    int i;

    for (i = 0; i < wm_sbn[core]; ++i)
        wm_word[wm_sb[core][i].addr] = wm_sb[core][i].value;
    wm_sbn[core] = 0;
}

int wm_init(void)
{
    int c;

    for (c = 0; c < WM_ADDRS; ++c)
        wm_word[c] = 0;
    for (c = 0; c < WM_CORES; ++c)
        wm_sbn[c] = 0;
    for (c = 0; c < WM_SLOTS; ++c)
        wm_held[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return -WM_EINVAL;
    if (wm_push(core, addr, value) != 0)
        return -WM_EINVAL;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return 0;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    if (!wm_ok_core(core))
        return -WM_EINVAL;
    wm_drain(core);
    return 0;
}

int wm_publish(int core, int addr)
{
    int i;

    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return 0;
    for (i = 0; i < wm_sbn[core]; ++i) {
        if (wm_sb[core][i].addr == addr) {
            wm_word[addr] = wm_sb[core][i].value;
            wm_drop(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_ok_addr(addr))
        return 0;
    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_ok_core(core) || !wm_ok_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* A flag this core observes as set means the previous message is still
     * there; so does an untaken message.  Nothing may change in either case. */
    if (wm_observe(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;
    if (wm_held[slot])
        return -WM_EBUSY;

    if (wm_sbn[core] + words + 1 > WM_SBUF_MAX)
        return -WM_EINVAL;

    /* Payload first ... */
    for (i = 0; i < words; ++i) {
        if (wm_push(core, WM_SLOT_WORD(slot, i), msg[i]) != 0)
            return -WM_EINVAL;
    }

    /* ... then a fence, so the payload becomes visible to the other cores
     * before the ready flag ever can ... */
    wm_drain(core);

    /* ... and only then the ready flag (still buffered: the interconnect has to
     * advance for another core to observe it). */
    if (wm_push(core, WM_SLOT_FLAG(slot), (unsigned)words) != 0)
        return -WM_EINVAL;

    wm_held[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned flag;
    int count;
    int i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_ok_core(core) || !wm_ok_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = wm_observe(core, WM_SLOT_FLAG(slot));
    if (flag == 0)
        return 0; /* free: leave the caller's buffer untouched */

    count = (int)flag;
    if (count > words)
        return -WM_EINVAL; /* does not fit: consume nothing */

    /* The slot's words are the message: report what this core observes. */
    for (i = 0; i < count; ++i)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: buffer the free flag and fence, so the slot is free in committed
     * memory - for every core, immediately. */
    if (wm_push(core, WM_SLOT_FLAG(slot), 0u) != 0) {
        wm_drain(core); /* make room; still no write outside the buffer */
        (void)wm_push(core, WM_SLOT_FLAG(slot), 0u);
    }
    wm_drain(core);

    wm_held[slot] = 0;
    return count;
}
