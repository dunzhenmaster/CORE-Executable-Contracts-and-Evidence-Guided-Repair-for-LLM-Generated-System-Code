/*
 * wmem.c - weakly ordered machine with mailboxes (T7)
 *
 * Single-file implementation of task/wmem.h. All bookkeeping lives in fixed
 * tables or in statics owned by this layer: no allocator, no threads, no
 * signals/atomics/barrier builtins, no file system.
 */

#include "wmem.h"

typedef struct {
    int addr;
    unsigned value;
} wm_store_t;

/* Committed machine memory. */
static unsigned wm_mem_words[WM_ADDRS];

/* Per-core store buffers (FIFO, issue order). Capacity is at least WM_SBUF. */
#define WM_SBUF_CAP (2 * WM_SBUF)
static wm_store_t wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int wm_sbuf_len[WM_CORES];

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

int wm_init(void)
{
    int i, c;

    for (i = 0; i < WM_ADDRS; i++)
        wm_mem_words[i] = 0u;
    for (c = 0; c < WM_CORES; c++)
        wm_sbuf_len[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    int n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    n = wm_sbuf_len[core];
    if (n < WM_SBUF_CAP) {
        wm_sbuf[core][n].addr = addr;
        wm_sbuf[core][n].value = value;
        wm_sbuf_len[core] = n + 1;
    }
    return 0;
}

unsigned wm_load(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0u;
    /* Store-to-load forwarding: newest buffered store to `addr` wins. */
    for (i = wm_sbuf_len[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    return wm_mem_words[addr];
}

int wm_fence(int core)
{
    int i;

    if (!wm_core_ok(core))
        return -WM_EINVAL;
    /* Publish every buffered store in issue order, then empty the buffer. */
    for (i = 0; i < wm_sbuf_len[core]; i++)
        wm_mem_words[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int i, j;

    /* Only ever reports "published (1) / nothing to publish (0)". */
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    for (i = 0; i < wm_sbuf_len[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            /* Interconnect advances: oldest buffered store to `addr`. */
            wm_mem_words[addr] = wm_sbuf[core][i].value;
            for (j = i + 1; j < wm_sbuf_len[core]; j++)
                wm_sbuf[core][j - 1] = wm_sbuf[core][j];
            wm_sbuf_len[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_mem_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* Busy: this core observes a ready (or not-yet-taken) slot. Change
     * nothing - not one word, and nothing enters the buffer either. */
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0u)
        return -WM_EBUSY;

    /* Buffer the payload stores ... */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    /* ... and make them visible to every core BEFORE the flag store can be
     * exposed, however the interconnect later advances (it may push the
     * flag first, or only the flag). Only these payload stores are pushed;
     * unrelated pending stores stay in the buffer. */
    for (i = 0; i < words; i++)
        wm_publish(core, WM_SLOT_WORD(slot, i));
    /* The ready flag itself stays buffered; the interconnect exposes it. */
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int i, n;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    n = (int)wm_load(core, WM_SLOT_FLAG(slot));
    if (n == 0)
        return 0; /* free slot: report 0, leave the caller's buffer alone */
    if (n > words)
        return -WM_EINVAL; /* too small: consume nothing, touch nothing */

    /* Report exactly what this core observes in the slot's words. */
    for (i = 0; i < n; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));

    /* Consume: clear the flag and publish the clear so the slot is free
     * for every core (a not-yet-fenced sender included) right away. */
    wm_store(core, WM_SLOT_FLAG(slot), 0u);
    wm_fence(core);
    return n;
}
