/*
 * wmem.c - a deterministic model of a weakly ordered machine with mailboxes.
 *
 * Everything lives in fixed static tables: no allocator, no threads, no
 * signals, no atomics. The driver runs one core at a time, so one API call is
 * one uninterruptible machine action and no locking is needed.
 *
 * Layout of the state:
 *   - wm_words[]  : the committed word array (also holds the mailbox words,
 *                   which wm_send/wm_recv own; a driver only stores to the
 *                   scratch words at WM_SLOTS * (WM_MSGWORDS + 1) and above).
 *   - wm_sbuf[c]  : core c's store buffer, in issue order, oldest first.
 *                   wm_publish may remove any *one* entry (the oldest store to
 *                   a given address), so the buffer is a compacted array that
 *                   keeps its issue order.
 */

#include "wmem.h"

/* Room for more than WM_SBUF buffered stores. The driver is promised to stay
 * below WM_SBUF; a pathological caller overflowing this is handled by letting
 * the interconnect silently advance the oldest store, as real hardware would. */
#define WM_SBUF_CAP (WM_SBUF * 4)

typedef struct {
    int      addr;
    unsigned value;
} wm_sbuf_entry;

static unsigned      wm_words[WM_ADDRS];
static wm_sbuf_entry wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int           wm_sbuf_len[WM_CORES];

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

int wm_init(void)
{
    int c, i;

    for (i = 0; i < WM_ADDRS; i++)
        wm_words[i] = 0u;

    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_len[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            wm_sbuf[c][i].addr  = 0;
            wm_sbuf[c][i].value = 0u;
        }
    }

    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    int n, i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;

    n = wm_sbuf_len[core];

    if (n >= WM_SBUF_CAP) {
        /* Buffer overflowing: commit the oldest store instead of dropping it. */
        wm_words[wm_sbuf[core][0].addr] = wm_sbuf[core][0].value;
        for (i = 1; i < WM_SBUF_CAP; i++)
            wm_sbuf[core][i - 1] = wm_sbuf[core][i];
        n = WM_SBUF_CAP - 1;
    }

    wm_sbuf[core][n].addr  = addr;
    wm_sbuf[core][n].value = value;
    wm_sbuf_len[core] = n + 1;

    return 0;
}

unsigned wm_load(int core, int addr)
{
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0u;

    /* The core observes its own newest buffered store to the address. */
    for (i = wm_sbuf_len[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    }

    return wm_words[addr];
}

int wm_fence(int core)
{
    int i;

    if (!wm_core_ok(core))
        return -WM_EINVAL;

    /* Publish every buffered store, in the order it was issued. */
    for (i = 0; i < wm_sbuf_len[core]; i++)
        wm_words[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_len[core] = 0;

    return 0;
}

int wm_publish(int core, int addr)
{
    int i, j, n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;

    n = wm_sbuf_len[core];

    /* The oldest buffered store to `addr`, even if newer stores to other
     * addresses are still buffered ahead of it. */
    for (i = 0; i < n; i++) {
        if (wm_sbuf[core][i].addr != addr)
            continue;

        wm_words[addr] = wm_sbuf[core][i].value;
        for (j = i + 1; j < n; j++)
            wm_sbuf[core][j - 1] = wm_sbuf[core][j];
        wm_sbuf_len[core] = n - 1;
        return 1;
    }

    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;
    return wm_words[addr];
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

    /* The previous message has not been taken yet. */
    if (wm_words[WM_SLOT_FLAG(slot)] != 0u)
        return -WM_EBUSY;

    /* The message becomes visible as one machine action: the payload is
     * committed first and the readiness word last, so a concurrent wm_recv
     * either sees the slot free or sees the whole payload. */
    for (i = 0; i < words; i++)
        wm_words[WM_SLOT_WORD(slot, i)] = msg[i];
    wm_words[WM_SLOT_FLAG(slot)] = (unsigned)words;

    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned len;
    unsigned i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 0)             /* a negative word count is not a buffer */
        return -WM_EINVAL;

    len = wm_words[WM_SLOT_FLAG(slot)];
    if (len == 0u)
        return 0;              /* free slot: the caller's buffer is untouched */

    if (len > (unsigned)WM_MSGWORDS)
        len = (unsigned)WM_MSGWORDS;   /* defensive: never overrun the slot */

    /* Too little room: consume nothing (in particular do not touch msg). */
    if (words < (int)len)
        return -WM_EINVAL;

    for (i = 0; i < len; i++)
        msg[i] = wm_words[WM_SLOT_WORD(slot, i)];

    /* Consume: the slot is free again for every core. */
    wm_words[WM_SLOT_FLAG(slot)] = 0u;

    return (int)len;
}
