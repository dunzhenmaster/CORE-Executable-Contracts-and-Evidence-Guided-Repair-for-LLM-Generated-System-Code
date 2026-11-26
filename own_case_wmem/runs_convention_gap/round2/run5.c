/*
 * wmem.c -- implementation of the deterministic weakly ordered machine with
 * mailboxes declared in wmem.h.
 *
 * What lives where
 * ----------------
 *  wm_committed[]   the machine's committed words: what wm_mem() reports and
 *                   what a core falls back to when it has nothing buffered.
 *  wm_sbuf[c][]     core c's store buffer: a FIFO of (addr, value) pairs in
 *                   issue order.  wm_load() scans it newest first, wm_fence()
 *                   commits it front to back, wm_publish() commits and removes
 *                   the oldest entry for one address.
 *  wm_slot_*[]      the layer's authoritative copy of each mailbox.  The machine
 *                   words of a slot are only a mirror of it: wm_send() buffers
 *                   those words in the sender's store buffer like any other
 *                   write (so they stay invisible to the other cores until the
 *                   interconnect publishes them), while wm_recv() hands out the
 *                   payload from the layer's copy.  That is what keeps a
 *                   received message whole even when the interconnect exposes
 *                   the readiness word long before the payload words.
 */

#include "wmem.h"

#define WM_SBUF_CAP 1024

typedef struct {
    int      addr;
    unsigned val;
} wm_memop;

static unsigned wm_committed[WM_ADDRS];
static wm_memop  wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int       wm_sbuf_n[WM_CORES];

static int      wm_slot_busy[WM_SLOTS];  /* a message is pending (not taken yet) */
static int      wm_slot_len[WM_SLOTS];   /* words the pending message carries */
static unsigned wm_slot_msg[WM_SLOTS][WM_MSGWORDS];

/* ------------------------------------------------------------------ helpers */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Does addr belong to the mailbox words of slot s? */
static int wm_slot_addr(int slot, int addr)
{
    int i;

    if (addr == WM_SLOT_FLAG(slot))
        return 1;
    for (i = 0; i < WM_MSGWORDS; i++)
        if (addr == WM_SLOT_WORD(slot, i))
            return 1;
    return 0;
}

/* Commit the entry at index idx of core's buffer and remove it. */
static void wm_commit_at(int core, int idx)
{
    int i;

    wm_committed[wm_sbuf[core][idx].addr] = wm_sbuf[core][idx].val;
    for (i = idx; i + 1 < wm_sbuf_n[core]; i++)
        wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_sbuf_n[core]--;
}

/* Drop the entry at index idx of core's buffer without committing it. */
static void wm_drop_at(int core, int idx)
{
    int i;

    for (i = idx; i + 1 < wm_sbuf_n[core]; i++)
        wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_sbuf_n[core]--;
}

/* Write val to addr on behalf of core: the write goes through core's store
 * buffer, and the interconnect drains that one store immediately, so the value
 * is committed and the buffer is left as it was. */
static void wm_write_published(int core, int addr, unsigned val)
{
    if (wm_sbuf_n[core] < WM_SBUF_CAP) {
        wm_sbuf[core][wm_sbuf_n[core]].addr = addr;
        wm_sbuf[core][wm_sbuf_n[core]].val  = val;
        wm_sbuf_n[core]++;
        wm_commit_at(core, wm_sbuf_n[core] - 1);
    } else {
        wm_committed[addr] = val;
    }
}

/* ------------------------------------------------------------------- the API */

int wm_init(void)
{
    int c, s, i;

    for (i = 0; i < WM_ADDRS; i++)
        wm_committed[i] = 0u;

    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_n[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            wm_sbuf[c][i].addr = 0;
            wm_sbuf[c][i].val  = 0u;
        }
    }

    for (s = 0; s < WM_SLOTS; s++) {
        wm_slot_busy[s] = 0;
        wm_slot_len[s]  = 0;
        for (i = 0; i < WM_MSGWORDS; i++)
            wm_slot_msg[s][i] = 0u;
    }

    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    if (wm_sbuf_n[core] >= WM_SBUF_CAP)
        return -WM_EBUSY;

    wm_sbuf[core][wm_sbuf_n[core]].addr = addr;
    wm_sbuf[core][wm_sbuf_n[core]].val  = value;
    wm_sbuf_n[core]++;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0u;

    /* a core observes its own newest buffered store to the address */
    for (i = wm_sbuf_n[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].val;

    return wm_committed[addr];
}

int wm_fence(int core)
{
    int i;

    if (!wm_core_ok(core))
        return -WM_EINVAL;

    /* publish everything buffered, in the order it was issued */
    for (i = 0; i < wm_sbuf_n[core]; i++)
        wm_committed[wm_sbuf[core][i].addr] = wm_sbuf[core][i].val;
    wm_sbuf_n[core] = 0;

    return 0;
}

int wm_publish(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;

    /* the oldest buffered store to this address; other addresses are free to
     * become visible in any order */
    for (i = 0; i < wm_sbuf_n[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_commit_at(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_committed[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_slot_busy[slot])
        return -WM_EBUSY;
    if (wm_sbuf_n[core] + words + 1 > WM_SBUF_CAP)
        return -WM_EBUSY;

    /* The payload words are buffered before the readiness word, so a fence
     * publishes the payload first and any single store the interconnect exposes
     * on its own is at most the readiness word.  The payload itself is handed
     * out by wm_recv from the layer's copy, so no interleaving of publishes can
     * expose a message that is not whole. */
    for (i = 0; i < words; i++) {
        wm_sbuf[core][wm_sbuf_n[core]].addr = WM_SLOT_WORD(slot, i);
        wm_sbuf[core][wm_sbuf_n[core]].val  = msg[i];
        wm_sbuf_n[core]++;
    }
    wm_sbuf[core][wm_sbuf_n[core]].addr = WM_SLOT_FLAG(slot);
    wm_sbuf[core][wm_sbuf_n[core]].val  = (unsigned)words;
    wm_sbuf_n[core]++;

    wm_slot_len[slot] = words;
    for (i = 0; i < WM_MSGWORDS; i++)
        wm_slot_msg[slot][i] = (i < words) ? msg[i] : 0u;
    wm_slot_busy[slot] = 1;

    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int len, i;

    /* arguments are judged before the slot is looked at */
    if (!wm_core_ok(core) || !wm_slot_ok(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    if (!wm_slot_busy[slot])
        return 0;                                   /* the slot is free */

    /* readiness is the slot's flag word as this core sees it: its own buffered
     * store to that word if it has one, otherwise the committed word - which is
     * set only once the interconnect has published the sender's store */
    if (wm_load(core, WM_SLOT_FLAG(slot)) == 0u)
        return 0;                                   /* not visible to this core */

    len = wm_slot_len[slot];
    if (words < len)
        return -WM_EINVAL;                          /* consumes nothing */

    for (i = 0; i < len; i++)
        msg[i] = wm_slot_msg[slot][i];

    /* Consume.  The message's buffered mailbox stores are obsolete now and are
     * dropped, then the slot's words are cleared through this core's buffer and
     * published at once, so the flag reads 0 for every core. */
    for (i = 0; i < WM_CORES; i++) {
        int j = 0;

        while (j < wm_sbuf_n[i]) {
            if (wm_slot_addr(slot, wm_sbuf[i][j].addr))
                wm_drop_at(i, j);
            else
                j++;
        }
    }
    wm_write_published(core, WM_SLOT_FLAG(slot), 0u);
    for (i = 0; i < WM_MSGWORDS; i++)
        wm_write_published(core, WM_SLOT_WORD(slot, i), 0u);

    wm_slot_busy[slot] = 0;
    wm_slot_len[slot]  = 0;

    return len;
}
