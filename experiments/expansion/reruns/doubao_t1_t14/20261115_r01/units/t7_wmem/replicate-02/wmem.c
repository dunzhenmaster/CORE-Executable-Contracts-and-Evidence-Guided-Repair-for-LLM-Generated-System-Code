#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * State (all fixed tables, no allocator, no threads):
 *   - wm_ram[]   : the WM_ADDRS committed machine words.
 *   - wm_sb[][]  : each core's store buffer, kept in issue order; index 0 is
 *                  the oldest buffered store. Entries may be removed from the
 *                  middle when the interconnect publishes one address while
 *                  stores to other addresses stay buffered.
 *   - wm_sbn[]   : number of buffered stores per core.
 *
 * Every machine-word write is appended to the issuing core's buffer first and
 * reaches wm_ram only through the single commit path used by wm_fence and
 * wm_publish. There is no unbuffered store.
 */

struct wm_ent {
    int addr;
    unsigned value;
};

static unsigned wm_ram[WM_ADDRS];
static struct wm_ent wm_sb[WM_CORES][WM_SBUF];
static int wm_sbn[WM_CORES];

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

/* What `core` observes at `addr`: its own newest buffered store, else RAM. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_sbn[core] - 1; i >= 0; --i) {
        if (wm_sb[core][i].addr == addr)
            return wm_sb[core][i].value;
    }
    return wm_ram[addr];
}

/* Append a store to the core's buffer. The driver keeps usage below WM_SBUF. */
static void wm_append(int core, int addr, unsigned value)
{
    if (wm_sbn[core] < WM_SBUF) {
        wm_sb[core][wm_sbn[core]].addr = addr;
        wm_sb[core][wm_sbn[core]].value = value;
        ++wm_sbn[core];
    }
}

/*
 * Commit the core's oldest buffered store to `addr` and remove it.
 * Returns 1 if a store was committed, 0 if the buffer has none for `addr`.
 * This is the one and only path by which a buffered store reaches wm_ram.
 */
static int wm_commit_oldest(int core, int addr)
{
    int i, k;

    for (i = 0; i < wm_sbn[core]; ++i) {
        if (wm_sb[core][i].addr != addr)
            continue;
        wm_ram[addr] = wm_sb[core][i].value;
        --wm_sbn[core];
        /* Shift the surviving entries down, preserving issue order. */
        for (k = i; k < wm_sbn[core]; ++k)
            wm_sb[core][k] = wm_sb[core][k + 1];
        return 1;
    }
    return 0;
}

/* Drain every buffered store to `addr`; the newest one ends up committed. */
static void wm_drain_addr(int core, int addr)
{
    while (wm_commit_oldest(core, addr))
        ;
}

int wm_init(void)
{
    int c, a;

    for (a = 0; a < WM_ADDRS; ++a)
        wm_ram[a] = 0u;
    for (c = 0; c < WM_CORES; ++c)
        wm_sbn[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    wm_append(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    int i;

    if (!wm_core_ok(core))
        return -WM_EINVAL;

    /* Publish in issue order, which is the buffer's front-to-back order. */
    for (i = 0; i < wm_sbn[core]; ++i)
        wm_ram[wm_sb[core][i].addr] = wm_sb[core][i].value;
    wm_sbn[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    /* A bad core or address simply publishes nothing. */
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    return wm_commit_oldest(core, addr);
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_ram[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* The sender's own observation decides whether the slot is still busy. */
    if (wm_observe(core, flag) != 0u)
        return -WM_EBUSY;

    /*
     * Buffer every payload word, then run the normal commit path on each
     * payload address so the payload is fully in committed memory before the
     * readiness flag is ever buffered. The flag store is appended last: while
     * it stays unpublished, other cores keep observing the old slot state, and
     * once the interconnect publishes it, every payload word is already
     * committed, so a receiver can never see a ready flag over stale data.
     */
    for (i = 0; i < words; ++i)
        wm_append(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (i = 0; i < words; ++i)
        wm_drain_addr(core, WM_SLOT_WORD(slot, i));

    wm_append(core, flag, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, len, i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    len = (int)wm_observe(core, flag);
    if (len == 0)
        return 0;                       /* free: caller's buffer untouched */

    if (words < len)
        return -WM_EINVAL;              /* too small: consume nothing */

    /*
     * Report exactly the words the receiving core observes (its own buffer
     * over committed RAM); the layer keeps no private copy of the message.
     */
    for (i = 0; i < len; ++i)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume through the caller's store buffer, like every other write:
     * once published, the slot is free in committed memory for every core. */
    wm_append(core, flag, 0u);
    return len;
}
