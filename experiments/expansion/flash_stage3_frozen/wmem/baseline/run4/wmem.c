/*
 * wmem.c - deterministic model of a weakly ordered machine with mailboxes.
 *
 * State:
 *   wm_words[]        committed machine words (the "interconnect" outcome)
 *   wm_sbuf[core][]   per-core store buffer, in issue order (oldest first)
 *
 * A store is only visible to its own core until it is published (by
 * wm_publish or by wm_fence).  Mailbox words live in the same address space
 * as the machine words, so a message is only ever the words in that space;
 * the layer keeps no private copy of a pending message.
 *
 * Message protocol (release ordering):
 *   wm_send writes the payload, fences (so the payload is committed before
 *   any flag store can reach the other cores), and then buffers the flag.
 *   Only the flag is left for the interconnect to publish, so no receiver
 *   can ever observe a ready flag with a payload that is not all there.
 *
 * Consume protocol (make the slot free for everyone):
 *   wm_recv stores 0 into the flag and drains every buffered store to that
 *   flag word, in order, so the committed flag becomes 0 for every core.
 */

#include "wmem.h"

/* Plenty of room above WM_SBUF; if a core ever exceeds it the oldest store
 * is committed early, exactly like a hardware buffer spilling. */
#define WM_SBUF_CAP 1024

typedef struct {
    int addr;
    unsigned value;
} wm_entry;

static unsigned wm_words[WM_ADDRS];
static wm_entry wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int wm_sbuf_len[WM_CORES];

/* ------------------------------------------------------------------ */

static int wm_good_core(int core) { return core >= 0 && core < WM_CORES; }
static int wm_good_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_good_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Remove buffered entry idx from a core's buffer, keeping the order. */
static void wm_sbuf_drop(int core, int idx)
{
    int k;
    for (k = idx; k + 1 < wm_sbuf_len[core]; k++)
        wm_sbuf[core][k] = wm_sbuf[core][k + 1];
    wm_sbuf_len[core]--;
}

/* Append a store to the core's buffer. */
static void wm_sbuf_push(int core, int addr, unsigned value)
{
    if (wm_sbuf_len[core] >= WM_SBUF_CAP) {
        /* Buffer full: the oldest store spills out to memory. */
        wm_words[wm_sbuf[core][0].addr] = wm_sbuf[core][0].value;
        wm_sbuf_drop(core, 0);
    }
    wm_sbuf[core][wm_sbuf_len[core]].addr = addr;
    wm_sbuf[core][wm_sbuf_len[core]].value = value;
    wm_sbuf_len[core]++;
}

/* What `core` observes at `addr`: newest own buffered store, else committed. */
static unsigned wm_observe(int core, int addr)
{
    int k;
    for (k = wm_sbuf_len[core] - 1; k >= 0; k--)
        if (wm_sbuf[core][k].addr == addr)
            return wm_sbuf[core][k].value;
    return wm_words[addr];
}

/* ------------------------------------------------------------------ */

int wm_init(void)
{
    int c, k;
    for (k = 0; k < WM_ADDRS; k++)
        wm_words[k] = 0u;
    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_len[c] = 0;
        for (k = 0; k < WM_SBUF_CAP; k++) {
            wm_sbuf[c][k].addr = 0;
            wm_sbuf[c][k].value = 0u;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_good_core(core) || !wm_good_addr(addr))
        return -WM_EINVAL;
    wm_sbuf_push(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_good_core(core) || !wm_good_addr(addr))
        return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    int k;
    if (!wm_good_core(core))
        return -WM_EINVAL;
    for (k = 0; k < wm_sbuf_len[core]; k++)
        wm_words[wm_sbuf[core][k].addr] = wm_sbuf[core][k].value;
    wm_sbuf_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int k;
    if (!wm_good_core(core) || !wm_good_addr(addr))
        return 0;
    for (k = 0; k < wm_sbuf_len[core]; k++) {
        if (wm_sbuf[core][k].addr == addr) {
            wm_words[addr] = wm_sbuf[core][k].value;
            wm_sbuf_drop(core, k);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_good_addr(addr))
        return 0u;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_good_core(core) || !wm_good_slot(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* A message still sitting in the slot has not been taken yet. */
    if (wm_observe(core, WM_SLOT_FLAG(slot)) != 0u)
        return -WM_EBUSY;

    for (i = 0; i < words; i++)
        wm_sbuf_push(core, WM_SLOT_WORD(slot, i), msg[i]);

    /* Release: the whole payload must be committed before the flag can be
     * exposed by the interconnect. */
    wm_fence(core);

    wm_sbuf_push(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned flag;
    int i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_good_core(core) || !wm_good_slot(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = wm_observe(core, WM_SLOT_FLAG(slot));
    if (flag == 0u)
        return 0;
    if (flag > (unsigned)WM_MSGWORDS)
        return -WM_EINVAL;
    if ((int)flag > words)
        return -WM_EINVAL;  /* consumes nothing */

    /* The slot's words in memory are the message: read what this core
     * observes there, no private copy. */
    for (i = 0; i < (int)flag; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: clear the readiness word and push it all the way to memory so
     * the slot is free for every core, not just for the caller. */
    wm_sbuf_push(core, WM_SLOT_FLAG(slot), 0u);
    while (wm_publish(core, WM_SLOT_FLAG(slot)) != 0)
        ;

    return (int)flag;
}
