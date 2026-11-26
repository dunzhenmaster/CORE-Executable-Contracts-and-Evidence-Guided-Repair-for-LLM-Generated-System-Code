#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * All state lives in fixed static tables: one flat committed word array and,
 * per core, a compacted store buffer ordered by issue time (oldest at index 0).
 * Every machine-word write - mailbox words included - is first appended to the
 * calling core's store buffer and reaches committed memory only when published
 * by a fence, the interconnect (wm_publish), or the mailbox layer itself.
 */

/* The driver keeps below WM_SBUF stores of its own; the layer only ever adds a
 * handful of mailbox stores on top, so a fixed 128-entry table cannot overflow
 * under the documented usage. */
#define WM_BUF_CAP 128

struct wm_entry {
    int addr;
    unsigned value;
};

static unsigned wm_memory[WM_ADDRS];
static struct wm_entry wm_sbuf[WM_CORES][WM_BUF_CAP];
static int wm_count[WM_CORES];

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

int wm_init(void)
{
    int c, i;

    for (i = 0; i < WM_ADDRS; i++)
        wm_memory[i] = 0u;
    for (c = 0; c < WM_CORES; c++) {
        wm_count[c] = 0;
        for (i = 0; i < WM_BUF_CAP; i++) {
            wm_sbuf[c][i].addr = 0;
            wm_sbuf[c][i].value = 0u;
        }
    }
    return 0;
}

/* Append a store to the core's buffer, in issue order. */
static int wm_append(int core, int addr, unsigned value)
{
    if (wm_count[core] >= WM_BUF_CAP)
        return -1;
    wm_sbuf[core][wm_count[core]].addr = addr;
    wm_sbuf[core][wm_count[core]].value = value;
    wm_count[core]++;
    return 0;
}

/* What `core` observes at addr: its own newest buffered store, else memory. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_count[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    }
    return wm_memory[addr];
}

/* Commit buffered entry idx to memory and compact it out of the buffer. */
static void wm_publish_index(int core, int idx)
{
    int i;

    wm_memory[wm_sbuf[core][idx].addr] = wm_sbuf[core][idx].value;
    for (i = idx; i + 1 < wm_count[core]; i++)
        wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_count[core]--;
}

/* Drop buffered entry idx without committing it (a store consumed before it
 * was ever published). Scanning callers walk indices downward. */
static void wm_discard_index(int core, int idx)
{
    int i;

    for (i = idx; i + 1 < wm_count[core]; i++)
        wm_sbuf[core][i] = wm_sbuf[core][i + 1];
    wm_count[core]--;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    if (wm_append(core, addr, value) != 0)
        return -WM_EINVAL;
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
    if (!wm_core_ok(core))
        return -WM_EINVAL;
    while (wm_count[core] > 0)
        wm_publish_index(core, 0);
    return 0;
}

int wm_publish(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    /* Oldest buffered store to that address; stores to other addresses may
     * stay buffered, modelling out-of-order interconnect publication. */
    for (i = 0; i < wm_count[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_publish_index(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_memory[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, start, i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* Busy if the slot still carries a message as this core observes it. */
    if (wm_observe(core, flag) != 0u)
        return -WM_EBUSY;

    /* Payload words are buffered and committed in issue order first, so the
     * interconnect can never expose the readiness flag ahead of the payload.
     * The flag store is appended only afterwards and remains buffered. */
    start = wm_count[core];
    for (i = 0; i < words; i++) {
        if (wm_append(core, WM_SLOT_WORD(slot, i), msg[i]) != 0)
            return -WM_EINVAL;
    }
    for (i = 0; i < words; i++)
        wm_publish_index(core, start);

    if (wm_append(core, flag, (unsigned)words) != 0)
        return -WM_EINVAL;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, i;
    unsigned len;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    len = wm_observe(core, flag);
    if (len == 0u)
        return 0;                       /* free: caller's buffer untouched */
    if (words < (int)len)
        return -WM_EINVAL;             /* too small: consume nothing */

    /* Report exactly what this core observes in the slot's words. */
    for (i = 0; i < (int)len; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: retire any flag stores still private to this core, then run a
     * zero through the buffer and publish it, so the slot is free in committed
     * memory and therefore free for every core. */
    for (i = wm_count[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == flag)
            wm_discard_index(core, i);
    }
    if (wm_append(core, flag, 0u) != 0)
        return -WM_EINVAL;
    wm_publish_index(core, wm_count[core] - 1);

    return (int)len;
}
