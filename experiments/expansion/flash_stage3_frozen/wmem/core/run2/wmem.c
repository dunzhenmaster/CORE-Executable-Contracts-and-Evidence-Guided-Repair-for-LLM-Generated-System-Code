/*
 * wmem.c - weakly ordered machine with mailboxes (deterministic model).
 *
 * All state lives in fixed tables owned by this layer: the committed memory and
 * one FIFO store buffer per core.  No allocator, no threads, no signals.
 *
 * Ordering story for the mailboxes:
 *   Every write - payload and readiness flag alike - travels through the
 *   writer's store buffer, and the interconnect may expose buffered stores to
 *   different addresses in any order.  wm_send therefore pushes the payload
 *   words and immediately lets them become visible (draining the buffer for
 *   exactly those addresses) *before* the readiness flag store is issued.  The
 *   flag store stays buffered, so until it is published no other core observes
 *   the slot as ready; whoever does observe readiness can only do so after the
 *   complete payload is already committed.  wm_recv pushes the "free" flag and
 *   drains the flag address, so the release is visible to every core (and to a
 *   sender that never fenced) by the time it returns.
 */

#include "wmem.h"

typedef struct {
    int addr;
    unsigned value;
} wm_entry;

/* At least WM_SBUF stores must fit; a little headroom absorbs the layer's own
 * transient pushes (payload words are drained before the buffer could grow). */
#define WM_SBUF_CAP (WM_SBUF + 16)

static unsigned wm_committed[WM_ADDRS];
static wm_entry wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int wm_sbuf_len[WM_CORES];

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

static int wm_words_ok(int words)
{
    return words >= 1 && words <= WM_MSGWORDS;
}

/* Append one store to `core`'s buffer.  Returns 1 on success, 0 if full. */
static int wm_push(int core, int addr, unsigned value)
{
    int n = wm_sbuf_len[core];

    if (n >= WM_SBUF_CAP)
        return 0;
    wm_sbuf[core][n].addr = addr;
    wm_sbuf[core][n].value = value;
    wm_sbuf_len[core] = n + 1;
    return 1;
}

/* Publish `core`'s oldest buffered store to `addr`; 1 if one was published. */
static int wm_publish_one(int core, int addr)
{
    int n = wm_sbuf_len[core];
    int i, j;

    for (i = 0; i < n; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_committed[addr] = wm_sbuf[core][i].value;
            for (j = i; j + 1 < n; j++)
                wm_sbuf[core][j] = wm_sbuf[core][j + 1];
            wm_sbuf_len[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

/* Publish every store `core` has buffered for `addr`, oldest first. */
static void wm_drain_addr(int core, int addr)
{
    while (wm_publish_one(core, addr))
        ;
}

/* Value `core` observes at `addr`: newest own buffered store, else committed. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_sbuf_len[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    }
    return wm_committed[addr];
}

int wm_init(void)
{
    int c, a, i;

    for (a = 0; a < WM_ADDRS; a++)
        wm_committed[a] = 0u;
    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_len[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            wm_sbuf[c][i].addr = 0;
            wm_sbuf[c][i].value = 0u;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    if (!wm_push(core, addr, value))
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
    int i;
    int n;

    if (!wm_core_ok(core))
        return -WM_EINVAL;
    n = wm_sbuf_len[core];
    for (i = 0; i < n; i++)
        wm_committed[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    return wm_publish_one(core, addr);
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

    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL || !wm_words_ok(words))
        return -WM_EINVAL;

    /* A slot that looks ready has not been taken yet: refuse without touching
     * any word. */
    if (wm_observe(core, WM_SLOT_FLAG(slot)) != 0u)
        return -WM_EBUSY;

    /* Buffer the payload, then let it become visible while the readiness flag
     * is still private to this core: no interconnect schedule can expose the
     * flag before the payload it describes. */
    for (i = 0; i < words; i++)
        (void)wm_push(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (i = 0; i < words; i++)
        wm_drain_addr(core, WM_SLOT_WORD(slot, i));

    /* The readiness flag encodes the payload length; it stays buffered. */
    (void)wm_push(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned tmp[WM_MSGWORDS];
    unsigned flag;
    int count, i;

    /* Argument errors outrank an empty slot. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL || !wm_words_ok(words))
        return -WM_EINVAL;

    flag = wm_observe(core, WM_SLOT_FLAG(slot));
    if (flag == 0u)
        return 0; /* free slot: the caller's buffer stays untouched */

    if (flag > (unsigned)WM_MSGWORDS || (int)flag > words)
        return -WM_EINVAL; /* would not fit: consume nothing, write nothing */

    count = (int)flag;
    /* The slot's words in memory are the message: read what this core sees. */
    for (i = 0; i < count; i++)
        tmp[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Free the slot for every core, not just for the caller. */
    (void)wm_push(core, WM_SLOT_FLAG(slot), 0u);
    wm_drain_addr(core, WM_SLOT_FLAG(slot));

    for (i = 0; i < count; i++)
        msg[i] = tmp[i];
    return count;
}
