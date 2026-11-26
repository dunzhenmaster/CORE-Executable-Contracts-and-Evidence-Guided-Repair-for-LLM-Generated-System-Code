/*
 * wmem.c -- a deterministic model of a weakly ordered machine with mailboxes.
 *
 * The machine is a flat array of WM_ADDRS words plus one FIFO store buffer per
 * core.  No write ever reaches a word directly: a write is buffered and only
 * changes the committed word when it is published, either by a fence (all of
 * that core's buffered stores, in issue order) or by the interconnect
 * (wm_publish, one address at a time, which may drain a buffer out of order).
 *
 * Every byte of bookkeeping lives in the fixed tables below; nothing is
 * allocated, no threads and no signals are used.
 */

#include "wmem.h"

/*
 * A core's buffer holds more than WM_SBUF stores: the driver is only promised
 * that WM_SBUF is enough, and the mailbox code adds a store per not-yet-taken
 * message on top of the driver's own use.
 */
#define WM_SBUF_CAP 256

typedef struct {
    int      addr;
    unsigned value;
} wm_bufent;

static unsigned  wm_word[WM_ADDRS];                 /* committed memory */
static wm_bufent  wm_sbuf[WM_CORES][WM_SBUF_CAP];   /* per core, oldest first */
static int       wm_sbuf_n[WM_CORES];
static int       wm_held[WM_SLOTS];                 /* message sent, not taken */

static int wm_ok_core(int core) { return core >= 0 && core < WM_CORES; }
static int wm_ok_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_ok_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Commit buffer entry idx of core (the oldest pending store to its address). */
static void wm_commit(int core, int idx)
{
    int i;

    wm_word[wm_sbuf[core][idx].addr] = wm_sbuf[core][idx].value;
    for (i = idx + 1; i < wm_sbuf_n[core]; i++)
        wm_sbuf[core][i - 1] = wm_sbuf[core][i];
    wm_sbuf_n[core]--;
}

/* Buffer a store in a core's store buffer. */
static void wm_buffer(int core, int addr, unsigned value)
{
    if (wm_sbuf_n[core] >= WM_SBUF_CAP) {
        /* Out of contract while the driver honours WM_SBUF; make room by
         * making the oldest store visible instead of dropping it. */
        wm_commit(core, 0);
    }
    wm_sbuf[core][wm_sbuf_n[core]].addr  = addr;
    wm_sbuf[core][wm_sbuf_n[core]].value = value;
    wm_sbuf_n[core]++;
}

/* The interconnect advancing one address: publish the oldest buffered store to
 * addr.  1 if something was published, 0 otherwise. */
static int wm_pub(int core, int addr)
{
    int i;

    for (i = 0; i < wm_sbuf_n[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_commit(core, i);
            return 1;
        }
    }
    return 0;
}

/* Publish every buffered store of core, in the order issued; buffer empty. */
static void wm_fence_core(int core)
{
    int i;

    for (i = 0; i < wm_sbuf_n[core]; i++)
        wm_word[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbuf_n[core] = 0;
}

/* What core observes at addr: its own newest buffered store to addr if it has
 * one, otherwise the committed word. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_sbuf_n[core] - 1; i >= 0; i--) {
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    }
    return wm_word[addr];
}

/* Forget every buffered store to a slot's words, on every core.  A taken
 * message must not be able to reappear out of somebody's store buffer. */
static void wm_slot_drop(int slot)
{
    int lo = WM_SLOT_FLAG(slot);
    int hi = lo + WM_MSGWORDS;      /* flag word .. last payload word */
    int c, i;

    for (c = 0; c < WM_CORES; c++) {
        for (i = wm_sbuf_n[c] - 1; i >= 0; i--) {
            if (wm_sbuf[c][i].addr >= lo && wm_sbuf[c][i].addr <= hi) {
                int j;

                for (j = i + 1; j < wm_sbuf_n[c]; j++)
                    wm_sbuf[c][j - 1] = wm_sbuf[c][j];
                wm_sbuf_n[c]--;
            }
        }
    }
}

int wm_init(void)
{
    int c, a, s;

    for (a = 0; a < WM_ADDRS; a++)
        wm_word[a] = 0u;
    for (c = 0; c < WM_CORES; c++)
        wm_sbuf_n[c] = 0;
    for (s = 0; s < WM_SLOTS; s++)
        wm_held[s] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return -WM_EINVAL;
    wm_buffer(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    if (!wm_ok_core(core))
        return -WM_EINVAL;
    wm_fence_core(core);
    return 0;
}

int wm_publish(int core, int addr)
{
    if (!wm_ok_core(core) || !wm_ok_addr(addr))
        return 0;
    return wm_pub(core, addr);
}

unsigned wm_mem(int addr)
{
    if (!wm_ok_addr(addr))
        return 0u;
    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_ok_core(core) || !wm_ok_slot(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    if (wm_held[slot] || wm_word[WM_SLOT_FLAG(slot)] != 0u)
        return -WM_EBUSY;

    /*
     * The payload is buffered first and ordered by a fence, so the readiness
     * flag is the only store still pending when wm_send returns: whichever
     * word the interconnect publishes next, the flag cannot become visible
     * before the payload it announces, and a reader that sees the flag sees
     * the whole message.
     */
    for (i = 0; i < words; i++)
        wm_buffer(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_fence_core(core);
    wm_buffer(core, WM_SLOT_FLAG(slot), (unsigned)words);

    wm_held[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned got[WM_MSGWORDS];
    unsigned flag;
    int i, n;

    /* Arguments are judged before the slot is looked at, and a message that
     * does not fit is refused without consuming anything. */
    if (!wm_ok_core(core) || !wm_ok_slot(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = wm_observe(core, WM_SLOT_FLAG(slot));
    if (flag == 0u)
        return 0;
    if (flag > (unsigned)words || flag > (unsigned)WM_MSGWORDS)
        return -WM_EINVAL;

    n = (int)flag;
    for (i = 0; i < n; i++)
        got[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /*
     * Taking the message frees the slot for every core, so the free flag has
     * to be committed rather than left in this core's buffer, and no core may
     * still be holding a buffered store to the slot's words.
     */
    wm_slot_drop(slot);
    wm_buffer(core, WM_SLOT_FLAG(slot), 0u);
    wm_fence_core(core);
    wm_held[slot] = 0;

    for (i = 0; i < n; i++)
        msg[i] = got[i];
    return n;
}
