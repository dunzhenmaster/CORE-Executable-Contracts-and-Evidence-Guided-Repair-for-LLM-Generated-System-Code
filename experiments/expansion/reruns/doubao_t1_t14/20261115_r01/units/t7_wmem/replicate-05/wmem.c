#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * All state lives in fixed, file-scope tables: one flat committed word array
 * and one linear store buffer per core. A buffer entry records (addr, value)
 * in issue order. Reads consult the core's own newest buffered store for an
 * address first, then the committed memory, exactly as wmem.h describes.
 */

/* Generous fixed capacity: at least WM_SBUF, plus room for the stores the
 * layer itself buffers on wm_send/wm_recv. No allocator is ever used. */
#define WM_CAP (WM_SBUF * 2)

struct wm_ent {
    int      addr;
    unsigned value;
    /* Mailbox readiness stores are gated: the interconnect may not expose one
     * while an older buffered store (the message payload) is still pending,
     * so another core can never observe a ready flag over an unpublished
     * body. */
    int      gated;
};

static unsigned       wm_memory[WM_ADDRS];
static struct wm_ent  wm_buf[WM_CORES][WM_CAP];
static int            wm_n[WM_CORES];

static int wm_valid_core(int core)
{
    return core >= 0 && core < WM_CORES;
}

static int wm_valid_addr(int addr)
{
    return addr >= 0 && addr < WM_ADDRS;
}

static int wm_valid_slot(int slot)
{
    return slot >= 0 && slot < WM_SLOTS;
}

/* Append a store to a core's buffer. The driver promises to stay within the
 * documented bounds; if a buffer were ever full the store is simply dropped
 * rather than corrupting neighbouring tables. A `gated` store is a mailbox
 * readiness flag: wm_publish must not expose it while any older store of the
 * same core is still buffered. */
static void wm_push(int core, int addr, unsigned value, int gated)
{
    if (wm_n[core] < WM_CAP) {
        wm_buf[core][wm_n[core]].addr  = addr;
        wm_buf[core][wm_n[core]].value = value;
        wm_buf[core][wm_n[core]].gated = gated;
        wm_n[core]++;
    }
}

/* What `core` observes at `addr`: its own newest buffered store, otherwise
 * the committed word. Arguments are assumed validated. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_n[core] - 1; i >= 0; i--) {
        if (wm_buf[core][i].addr == addr)
            return wm_buf[core][i].value;
    }
    return wm_memory[addr];
}

int wm_init(void)
{
    int c, a;

    for (a = 0; a < WM_ADDRS; a++)
        wm_memory[a] = 0u;
    for (c = 0; c < WM_CORES; c++)
        wm_n[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return -WM_EINVAL;

    wm_push(core, addr, value, 0);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0u;

    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    int i;

    if (!wm_valid_core(core))
        return -WM_EINVAL;

    /* Publish in issue order; repeated stores to one address leave the
     * newest value committed, matching buffered observation. */
    for (i = 0; i < wm_n[core]; i++)
        wm_memory[wm_buf[core][i].addr] = wm_buf[core][i].value;
    wm_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int i, j;

    /* A bad core or address publishes nothing and reports 0. */
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0;

    for (i = 0; i < wm_n[core]; i++) {
        if (wm_buf[core][i].addr == addr) {
            /* A gated readiness flag may not be exposed before any older
             * buffered store (its message body). The interconnect therefore
             * publishes nothing for this address until those older stores
             * have drained. */
            if (wm_buf[core][i].gated && i > 0)
                return 0;
            wm_memory[addr] = wm_buf[core][i].value;
            /* Remove this, the oldest buffered store to addr, keeping the
             * issue order of every remaining entry. */
            for (j = i; j + 1 < wm_n[core]; j++)
                wm_buf[core][j] = wm_buf[core][j + 1];
            wm_n[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_valid_addr(addr))
        return 0u;
    return wm_memory[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, i;

    if (!wm_valid_core(core) || !wm_valid_slot(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* Readiness as the sender itself observes it: a slot this core already
     * took looks free through its own buffered flag=0 store even before that
     * store has been published. */
    if (wm_observe(core, flag) != 0u)
        return -WM_EBUSY;

    /* Every write goes through the store buffer. Payload words are buffered
     * first and the readiness flag last, so in buffer order the message body
     * precedes the word that marks it ready. */
    for (i = 0; i < words; i++)
        wm_push(core, WM_SLOT_WORD(slot, i), msg[i], 0);
    /* The readiness flag is gated so it cannot reach memory ahead of the
     * payload stores, however the interconnect interleaves addresses. */
    wm_push(core, flag, (unsigned)words, 1);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, n, i;

    /* Arguments are judged before the slot is looked at, so a bad word count
     * fails even when the slot happens to be free. */
    if (!wm_valid_core(core) || !wm_valid_slot(slot) ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    n = (int)wm_observe(core, flag);

    if (n == 0)
        return 0;                   /* free: caller's buffer is untouched */

    if (words < n)
        return -WM_EINVAL;          /* too small: consume nothing */

    /* Report exactly the words this core observes (own buffer over committed
     * memory); no private copy of a pending message is kept anywhere. */
    for (i = 0; i < n; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume by buffering flag=0. Once published the slot is free for every
     * core; until then this core still observes it as taken. */
    wm_push(core, flag, 0u, 0);
    return n;
}
