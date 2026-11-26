/*
 * wmem.c - a deterministic, weakly ordered machine with mailboxes.
 *
 * The machine is a flat array of WM_ADDRS committed words plus, per core, a
 * FIFO store buffer.  Nothing a core writes reaches the committed words except
 * by publishing a buffer entry: either wm_fence (the whole buffer, in issue
 * order) or wm_publish (one address, the oldest entry for it).  A core reading
 * through wm_load observes first its own newest buffered store to the address
 * (store-to-load forwarding) and only then the committed word.
 *
 * The mailbox protocol has to work with that, so wm_send arranges the store
 * buffer such that the ready flag can never become visible before the payload
 * it announces: every payload word is pushed and published at once, and only
 * then is the flag store queued.  When the flag is published, the payload is
 * already in the machine; no interleaving of wm_store/wm_publish can expose a
 * message whose payload is not there in full.
 */

#include "wmem.h"

/* Each core's store buffer capacity (must be at least WM_SBUF). */
#define WM_BUF_CAP 1024

typedef struct {
    int      addr;
    unsigned val;
} wm_sbe;

static unsigned  wm_mem_words[WM_ADDRS];
static wm_sbe    wm_buf[WM_CORES][WM_BUF_CAP];
static int       wm_nbuf[WM_CORES];
static int       wm_live[WM_SLOTS];   /* a message was sent and not taken yet */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* append one buffered store; returns its index, or -1 when the buffer is full */
static int wm_push(int core, int addr, unsigned val)
{
    int n = wm_nbuf[core];
    if (n >= WM_BUF_CAP) return -1;
    wm_buf[core][n].addr = addr;
    wm_buf[core][n].val  = val;
    wm_nbuf[core] = n + 1;
    return n;
}

/* drop entry i of core's buffer, keeping the issue order of the rest */
static void wm_remove_at(int core, int i)
{
    int n = wm_nbuf[core];
    for (int j = i; j + 1 < n; j++) wm_buf[core][j] = wm_buf[core][j + 1];
    wm_nbuf[core] = n - 1;
}

/* publish entry i of core's buffer (it must be a live entry) */
static void wm_commit_at(int core, int i)
{
    wm_mem_words[wm_buf[core][i].addr] = wm_buf[core][i].val;
    wm_remove_at(core, i);
}

/* discard every buffered store to addr on that core */
static void wm_drop_addr(int core, int addr)
{
    int n = wm_nbuf[core];
    int w = 0;
    for (int i = 0; i < n; i++)
        if (wm_buf[core][i].addr != addr) wm_buf[core][w++] = wm_buf[core][i];
    wm_nbuf[core] = w;
}

int wm_init(void)
{
    for (int a = 0; a < WM_ADDRS; a++) wm_mem_words[a] = 0;
    for (int c = 0; c < WM_CORES; c++) wm_nbuf[c] = 0;
    for (int s = 0; s < WM_SLOTS; s++) wm_live[s] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return -WM_EINVAL;
    if (wm_push(core, addr, value) < 0) return -WM_EINVAL;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    /* store-to-load forwarding: the core's own newest buffered store wins */
    for (int i = wm_nbuf[core] - 1; i >= 0; i--)
        if (wm_buf[core][i].addr == addr) return wm_buf[core][i].val;
    return wm_mem_words[addr];
}

int wm_fence(int core)
{
    if (!wm_core_ok(core)) return -WM_EINVAL;
    for (int i = 0; i < wm_nbuf[core]; i++)
        wm_mem_words[wm_buf[core][i].addr] = wm_buf[core][i].val;
    wm_nbuf[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    for (int i = 0; i < wm_nbuf[core]; i++) {
        if (wm_buf[core][i].addr == addr) {
            wm_commit_at(core, i);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr)) return 0;
    return wm_mem_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_live[slot] || wm_load(core, WM_SLOT_FLAG(slot)) != 0) return -WM_EBUSY;

    /* Push each payload word and publish it immediately, in order.  Once the
     * flag store below is the only thing left buffered, no core can ever
     * observe the flag without the whole payload already being in place: the
     * stores the interconnect may reorder are gone before the flag exists. */
    for (int i = 0; i < words; i++) {
        int idx = wm_push(core, WM_SLOT_WORD(slot, i), msg[i]);
        if (idx < 0) return -WM_EINVAL;
        wm_commit_at(core, idx);
    }

    /* the ready flag is queued last: it becomes visible only when this core
     * fences (in order, after the payload) or the interconnect publishes it */
    if (wm_push(core, WM_SLOT_FLAG(slot), (unsigned)words) < 0) return -WM_EINVAL;
    wm_live[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    unsigned flag = wm_load(core, WM_SLOT_FLAG(slot));
    if (flag == 0 || !wm_live[slot]) return 0;   /* nothing ready: buffer untouched */
    if ((int)flag > words) return -WM_EINVAL;    /* too small: consumes nothing */

    for (int i = 0; i < (int)flag; i++) msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    wm_live[slot] = 0;

    /* Free the slot for every core, not just for us.  Obsolete flag stores
     * still sitting in our own buffer are dropped, then the 0 goes into the
     * machine through the buffer (there is no unbuffered store). */
    wm_drop_addr(core, WM_SLOT_FLAG(slot));
    int idx = wm_push(core, WM_SLOT_FLAG(slot), 0u);
    if (idx >= 0) wm_commit_at(core, idx);

    return (int)flag;
}
