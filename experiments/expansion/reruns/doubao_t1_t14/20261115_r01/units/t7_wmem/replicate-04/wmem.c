#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * State (all fixed, layer-owned statics; no allocator, threads, signals or I/O):
 *   - wm_memory[] : the committed word array, what wm_mem() and cores with no
 *                   buffered store to an address observe.
 *   - wm_bufs[c]  : core c's store buffer, kept compacted in issue order.
 *
 * Ordering model:
 *   wm_store appends; wm_load observes the newest buffered store to the address
 *   else committed memory; wm_publish removes and commits the OLDEST buffered
 *   store to one address (per-address FIFO, arbitrary order across addresses);
 *   wm_fence commits the whole buffer in issue order.
 *
 * Mailbox protocol (see wm.h): every mailbox write goes through the sender's
 * store buffer.  wm_send buffers the payload words and runs them through the
 * normal publish path to committed memory BEFORE the readiness flag is even
 * buffered, so the interconnect can never expose a ready flag ahead of its
 * payload.  wm_recv reports the receiver's own observation of the slot words,
 * then buffers a flag clear and drains every buffered store to that flag word,
 * leaving the slot free in committed memory for every core.
 */

/* Driver stores stay below WM_SBUF; the layer only leaves one buffered flag per
 * busy slot plus transient entries that are drained inside the same call. */
#define WM_CAP (WM_SBUF + WM_SLOTS * (WM_MSGWORDS + 1) + 8)

struct wm_entry {
    int      addr;
    unsigned value;
};

struct wm_buf {
    int             count;
    struct wm_entry e[WM_CAP];
};

static unsigned      wm_memory[WM_ADDRS];
static struct wm_buf wm_bufs[WM_CORES];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* What `core` observes at `addr`: its own newest buffered store there,
 * otherwise the committed value. */
static unsigned observe(int core, int addr)
{
    const struct wm_buf *b = &wm_bufs[core];
    int i;

    for (i = b->count - 1; i >= 0; i--) {
        if (b->e[i].addr == addr)
            return b->e[i].value;
    }
    return wm_memory[addr];
}

static void append_store(int core, int addr, unsigned value)
{
    struct wm_buf *b = &wm_bufs[core];

    b->e[b->count].addr  = addr;
    b->e[b->count].value = value;
    b->count++;
}

/* Publish the core's oldest buffered store to `addr`.
 * Returns 1 when a store was published, 0 when none was buffered for it. */
static int publish_one(int core, int addr)
{
    struct wm_buf *b = &wm_bufs[core];
    int i, j;

    for (i = 0; i < b->count; i++) {
        if (b->e[i].addr != addr)
            continue;
        wm_memory[addr] = b->e[i].value;
        for (j = i; j + 1 < b->count; j++)
            b->e[j] = b->e[j + 1];
        b->count--;
        return 1;
    }
    return 0;
}

/* Run every buffered store this core has to `addr` through the interconnect. */
static void drain_addr(int core, int addr)
{
    while (publish_one(core, addr)) {
        /* drain */
    }
}

int wm_init(void)
{
    int a, c;

    for (a = 0; a < WM_ADDRS; a++)
        wm_memory[a] = 0u;
    for (c = 0; c < WM_CORES; c++)
        wm_bufs[c].count = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!core_ok(core) || !addr_ok(addr))
        return -WM_EINVAL;
    append_store(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!core_ok(core) || !addr_ok(addr))
        return 0u;
    return observe(core, addr);
}

int wm_fence(int core)
{
    struct wm_buf *b;
    int i;

    if (!core_ok(core))
        return -WM_EINVAL;
    b = &wm_bufs[core];
    for (i = 0; i < b->count; i++)
        wm_memory[b->e[i].addr] = b->e[i].value;
    b->count = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    if (!core_ok(core) || !addr_ok(addr))
        return 0;
    return publish_one(core, addr);
}

unsigned wm_mem(int addr)
{
    if (!addr_ok(addr))
        return 0u;
    return wm_memory[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, i;

    if (!core_ok(core) || !slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* Busy as observed by this core: its own buffered flag or a committed
     * message nobody has taken yet. */
    if (observe(core, flag) != 0u)
        return -WM_EBUSY;

    /* Stage 1: every payload word goes through the store buffer like any other
     * write, and is pushed to committed memory before the flag exists. */
    for (i = 0; i < words; i++)
        append_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (i = 0; i < words; i++)
        drain_addr(core, WM_SLOT_WORD(slot, i));

    /* Stage 2: buffer the readiness flag last and leave it for the
     * interconnect.  Until it is published other cores keep seeing the old
     * slot state; once they see it, the whole payload is already committed. */
    append_store(core, flag, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, n, i;

    /* Arguments are judged before the slot is looked at. */
    if (!core_ok(core) || !slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    n = (int)observe(core, flag);
    if (n == 0)
        return 0;
    if (words < n)
        return -WM_EINVAL;

    /* Report exactly what this core observes in the slot's words. */
    for (i = 0; i < n; i++)
        msg[i] = observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: buffer the clear, then publish all of this core's buffered
     * stores to the flag word so the last committed value is zero - free for
     * every core, not just the caller. */
    append_store(core, flag, 0u);
    drain_addr(core, flag);
    return n;
}
