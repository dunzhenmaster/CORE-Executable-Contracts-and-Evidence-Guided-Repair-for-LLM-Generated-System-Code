/*
 * wmem.c -- a deterministic model of a small weakly ordered multiprocessor
 *           with per core store buffers and four mailboxes.
 *
 * The whole state of the layer lives in the fixed tables below (no dynamic
 * memory, no threads, no signals):
 *
 *   wm_words[]      the committed machine memory: what the interconnect and
 *                   wm_mem() see.  A store only reaches it when it is
 *                   published, by wm_publish() or by a wm_fence().
 *   wm_sbuf[]       one FIFO store buffer per core.  Entries keep their issue
 *                   order; several entries may target the same address.
 *   wm_slot_full[]  the mailbox bookkeeping: a slot is occupied from the
 *                   moment wm_send() accepts a message until the wm_recv()
 *                   that takes that message.  It is what keeps two cores from
 *                   filling one slot at the same time and tearing a message.
 */
#include "wmem.h"

#define WM_SBUF_MAX 256 /* a core must buffer at least WM_SBUF (64) stores */

typedef struct {
    int      addr;
    unsigned value;
} wm_store_t;

static unsigned   wm_words[WM_ADDRS];
static wm_store_t wm_sbuf[WM_CORES][WM_SBUF_MAX];
static int        wm_sbuf_len[WM_CORES];
static int        wm_slot_full[WM_SLOTS];

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Buffer one store in `core`.  Returns 0, or -WM_EINVAL when the buffer is
 * full (the driver keeps its own use well below WM_SBUF, so this is only a
 * guard). */
static int wm_buf_put(int core, int addr, unsigned value)
{
    int n = wm_sbuf_len[core];

    if (n >= WM_SBUF_MAX)
        return -WM_EINVAL;
    wm_sbuf[core][n].addr  = addr;
    wm_sbuf[core][n].value = value;
    wm_sbuf_len[core] = n + 1;
    return 0;
}

/* Publish the oldest buffered store to `addr` (per address FIFO, like the
 * interconnect).  Returns 1 and the carried value, or 0. */
static int wm_buf_take(int core, int addr, unsigned *value)
{
    int n = wm_sbuf_len[core];
    int i, j;

    for (i = 0; i < n; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            *value = wm_sbuf[core][i].value;
            for (j = i + 1; j < n; j++)
                wm_sbuf[core][j - 1] = wm_sbuf[core][j];
            wm_sbuf_len[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

/* Drain every buffered store to `addr`, oldest first, into memory. */
static void wm_buf_drain(int core, int addr)
{
    unsigned value;

    while (wm_buf_take(core, addr, &value))
        wm_words[addr] = value;
}

/* What `core` observes at `addr`: its own newest buffered store, else the
 * committed value. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_sbuf_len[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    return wm_words[addr];
}

int wm_init(void)
{
    int c, i, a, s;

    for (a = 0; a < WM_ADDRS; a++)
        wm_words[a] = 0;
    for (s = 0; s < WM_SLOTS; s++)
        wm_slot_full[s] = 0;
    for (c = 0; c < WM_CORES; c++) {
        wm_sbuf_len[c] = 0;
        for (i = 0; i < WM_SBUF_MAX; i++) {
            wm_sbuf[c][i].addr  = 0;
            wm_sbuf[c][i].value = 0;
        }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;
    return wm_buf_put(core, addr, value);
}

unsigned wm_load(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    int i, n;

    if (!wm_core_ok(core))
        return -WM_EINVAL;
    n = wm_sbuf_len[core];
    for (i = 0; i < n; i++)
        wm_words[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    unsigned value;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;
    if (!wm_buf_take(core, addr, &value))
        return 0;
    wm_words[addr] = value;
    return 1;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0;
    return wm_words[addr];
}

/*
 * Mailbox protocol.
 *
 * The slot words are ordinary machine words, so a message reaches another core
 * only through that core's store buffer.  The two things the layer has to
 * arrange are:
 *
 *  - nobody may observe a ready slot whose payload is still buffered.  The
 *    readiness word therefore goes into the buffer only after the payload
 *    words are committed: the interconnect may still publish the two in any
 *    order it likes, but by then the payload is already in memory.
 *  - taking a message must free the slot for every core, so the release (a 0
 *    in the readiness word) is committed before wm_recv() returns, and the
 *    slot bookkeeping is dropped with it.
 */
int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    /* A message that no core has taken yet still occupies the slot. */
    if (wm_slot_full[slot])
        return -WM_EBUSY;
    if (wm_observe(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;

    /* Stage the payload... */
    for (i = 0; i < words; i++) {
        int rc = wm_buf_put(core, WM_SLOT_WORD(slot, i), msg[i]);
        if (rc != 0)
            return rc;
    }
    /* ...commit it before the readiness word can be buffered... */
    for (i = 0; i < words; i++)
        wm_buf_drain(core, WM_SLOT_WORD(slot, i));
    /* ...and only then hand the readiness word to the interconnect. */
    {
        int rc = wm_buf_put(core, WM_SLOT_FLAG(slot), (unsigned)words);
        if (rc != 0)
            return rc;
    }
    wm_slot_full[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned n, i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    n = wm_observe(core, WM_SLOT_FLAG(slot));
    if (n == 0)
        return 0; /* free: the caller's buffer stays untouched */
    if (n > (unsigned)words)
        return -WM_EINVAL; /* too small: consumes nothing */

    for (i = 0; i < n; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, (int)i));

    /* Release the slot for every core, not only for the caller. */
    if (wm_buf_put(core, WM_SLOT_FLAG(slot), 0u) != 0)
        return -WM_EINVAL;
    wm_buf_drain(core, WM_SLOT_FLAG(slot));
    wm_slot_full[slot] = 0;
    return (int)n;
}
