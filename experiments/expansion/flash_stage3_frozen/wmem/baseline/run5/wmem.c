#include "wmem.h"

/*
 * Deterministic model of a small weakly ordered machine.
 *
 * All bookkeeping lives in this translation unit: the committed word array,
 * one store buffer per core, and a per-slot "message outstanding" marker.
 */

#define WM_BUF_CAP 256

struct wm_entry {
    int addr;
    unsigned value;
};

struct wm_core_state {
    struct wm_entry buf[WM_BUF_CAP];
    int count;
};

static unsigned wm_words[WM_ADDRS];
static struct wm_core_state wm_cores[WM_CORES];
static int wm_outstanding[WM_SLOTS];

static int wm_core_ok(int core)
{
    return core >= 0 && core < WM_CORES;
}

static int wm_addr_ok(int addr)
{
    return addr >= 0 && addr < WM_ADDRS;
}

static int wm_slot_ok(int slot)
{
    return slot >= 0 && slot < WM_SLOTS;
}

/* Push every store this core has buffered for addr out to memory. */
static void wm_drain_addr(int core, int addr)
{
    while (wm_publish(core, addr) == 1) {
        /* keep draining until the buffer has nothing left for addr */
    }
}

int wm_init(void)
{
    int i;

    for (i = 0; i < WM_ADDRS; i++)
        wm_words[i] = 0;
    for (i = 0; i < WM_CORES; i++)
        wm_cores[i].count = 0;
    for (i = 0; i < WM_SLOTS; i++)
        wm_outstanding[i] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    struct wm_core_state *c;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    c = &wm_cores[core];
    if (c->count >= WM_BUF_CAP)
        return -WM_EINVAL;
    c->buf[c->count].addr = addr;
    c->buf[c->count].value = value;
    c->count++;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    struct wm_core_state *c;
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    c = &wm_cores[core];
    /* A core sees its own newest buffered store to the address. */
    for (i = c->count - 1; i >= 0; i--) {
        if (c->buf[i].addr == addr)
            return c->buf[i].value;
    }
    return wm_words[addr];
}

int wm_fence(int core)
{
    struct wm_core_state *c;
    int i;

    if (!wm_core_ok(core))
        return -WM_EINVAL;
    c = &wm_cores[core];
    /* Issue order: later buffered stores to the same word win. */
    for (i = 0; i < c->count; i++)
        wm_words[c->buf[i].addr] = c->buf[i].value;
    c->count = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    struct wm_core_state *c;
    int i;
    int j;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    c = &wm_cores[core];
    for (i = 0; i < c->count; i++) {
        if (c->buf[i].addr == addr) {
            wm_words[addr] = c->buf[i].value;
            for (j = i + 1; j < c->count; j++)
                c->buf[j - 1] = c->buf[j];
            c->count--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    struct wm_core_state *c;
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* A message that has not been taken yet keeps the slot busy, whether or
     * not the sender's readiness store has become visible yet. */
    if (wm_outstanding[slot])
        return -WM_EBUSY;
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;

    c = &wm_cores[core];
    if (c->count + words + 1 > WM_BUF_CAP)
        return -WM_EINVAL;

    /*
     * Stage the payload in the store buffer and let the interconnect take it
     * right away; only afterwards is the readiness flag buffered.  The flag
     * can therefore never become visible before the payload it announces,
     * however the interconnect later interleaves the two cores.
     */
    for (i = 0; i < words; i++) {
        int rc = wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);

        if (rc != 0)
            return rc;
    }
    for (i = 0; i < words; i++)
        wm_drain_addr(core, WM_SLOT_WORD(slot, i));
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    wm_outstanding[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    struct wm_core_state *c;
    unsigned payload[WM_MSGWORDS];
    unsigned flag;
    int i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = wm_load(core, WM_SLOT_FLAG(slot));
    if (flag == 0)
        return 0;
    if (flag > (unsigned)WM_MSGWORDS)
        return 0;
    if (flag > (unsigned)words)
        return -WM_EINVAL;

    c = &wm_cores[core];
    if (c->count >= WM_BUF_CAP)
        return -WM_EINVAL;

    /* The message is what this core observes in the slot's words. */
    for (i = 0; i < (int)flag; i++)
        payload[i] = wm_load(core, WM_SLOT_WORD(slot, i));

    /*
     * Consume it: clear the readiness word through the buffer and push that
     * store out, so the slot becomes free for every core, not just us.
     */
    wm_store(core, WM_SLOT_FLAG(slot), 0);
    wm_drain_addr(core, WM_SLOT_FLAG(slot));
    wm_outstanding[slot] = 0;

    for (i = 0; i < (int)flag; i++)
        msg[i] = payload[i];
    return (int)flag;
}
