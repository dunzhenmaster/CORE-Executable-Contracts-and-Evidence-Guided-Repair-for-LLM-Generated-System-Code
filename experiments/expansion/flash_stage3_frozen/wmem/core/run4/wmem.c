/* wmem.c - weakly ordered machine with mailboxes (T7)
 *
 * One fixed store buffer per core (FIFO), a flat committed word array, and
 * four mailbox slots.  All bookkeeping is static; the system allocator,
 * threads, signals and the file system are not used.
 */

#include "wmem.h"

/* Room for WM_SBUF driver stores plus the transient stores wm_send issues. */
#define WM_SBUF_CAP (WM_SBUF + WM_MSGWORDS + 1)

typedef struct {
    int addr;
    unsigned value;
} wm_sbe;

static unsigned wm_words[WM_ADDRS];
static wm_sbe   wm_buf[WM_CORES][WM_SBUF_CAP];
static int      wm_cnt[WM_CORES];
static int      wm_busy[WM_SLOTS];   /* message sent, not taken yet */

static int wm_bad_core(int core)
{
    return core < 0 || core >= WM_CORES;
}

static int wm_bad_addr(int addr)
{
    return addr < 0 || addr >= WM_ADDRS;
}

static int wm_bad_slot(int slot)
{
    return slot < 0 || slot >= WM_SLOTS;
}

/* What `core` observes at `addr`: its own newest buffered store, else memory. */
static unsigned wm_observe(int core, int addr)
{
    int i;

    for (i = wm_cnt[core] - 1; i >= 0; --i) {
        if (wm_buf[core][i].addr == addr)
            return wm_buf[core][i].value;
    }
    return wm_words[addr];
}

static void wm_push(int core, int addr, unsigned value)
{
    int n = wm_cnt[core];
    int i;

    if (n >= WM_SBUF_CAP) {
        /* Unreachable under the model's capacity guarantee; keep memory
         * coherent by committing the oldest buffered store first. */
        wm_words[wm_buf[core][0].addr] = wm_buf[core][0].value;
        for (i = 1; i < n; ++i)
            wm_buf[core][i - 1] = wm_buf[core][i];
        --n;
    }
    wm_buf[core][n].addr = addr;
    wm_buf[core][n].value = value;
    wm_cnt[core] = n + 1;
}

/* Commit and remove the newest buffered store (used right after a push). */
static void wm_commit_newest(int core)
{
    int n = wm_cnt[core] - 1;

    if (n < 0)
        return;
    wm_words[wm_buf[core][n].addr] = wm_buf[core][n].value;
    wm_cnt[core] = n;
}

/* Forget every buffered store `core` still has for `addr`. */
static void wm_drop_addr(int core, int addr)
{
    int n = wm_cnt[core];
    int w = 0;
    int i;

    for (i = 0; i < n; ++i) {
        if (wm_buf[core][i].addr != addr)
            wm_buf[core][w++] = wm_buf[core][i];
    }
    wm_cnt[core] = w;
}

int wm_init(void)
{
    int c;
    int i;

    for (i = 0; i < WM_ADDRS; ++i)
        wm_words[i] = 0u;
    for (c = 0; c < WM_CORES; ++c) {
        wm_cnt[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; ++i) {
            wm_buf[c][i].addr = 0;
            wm_buf[c][i].value = 0u;
        }
    }
    for (i = 0; i < WM_SLOTS; ++i)
        wm_busy[i] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (wm_bad_core(core) || wm_bad_addr(addr))
        return -WM_EINVAL;
    wm_push(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (wm_bad_core(core) || wm_bad_addr(addr))
        return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    int i;

    if (wm_bad_core(core))
        return -WM_EINVAL;
    for (i = 0; i < wm_cnt[core]; ++i)
        wm_words[wm_buf[core][i].addr] = wm_buf[core][i].value;
    wm_cnt[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int i;
    int n;

    if (wm_bad_core(core) || wm_bad_addr(addr))
        return 0;
    n = wm_cnt[core];
    for (i = 0; i < n; ++i) {
        if (wm_buf[core][i].addr == addr) {
            wm_words[addr] = wm_buf[core][i].value;
            for (; i + 1 < n; ++i)
                wm_buf[core][i] = wm_buf[core][i + 1];
            wm_cnt[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (wm_bad_addr(addr))
        return 0u;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag;
    int i;

    if (wm_bad_core(core) || wm_bad_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* Observed readiness or an outstanding (possibly unpublished) message
     * means the slot still holds a message: refuse without touching anything. */
    if (wm_observe(core, flag) != 0u)
        return -WM_EBUSY;
    if (wm_busy[slot])
        return -WM_EBUSY;

    /* Make the payload visible before the readiness flag can become visible
     * to anybody: each payload store is pushed and published at once, so even
     * an interconnect that exposes only the flag cannot expose it without the
     * complete payload already committed. */
    for (i = 0; i < words; ++i) {
        wm_push(core, WM_SLOT_WORD(slot, i), msg[i]);
        wm_commit_newest(core);
    }

    /* Readiness travels through the store buffer: other cores see it only
     * when the interconnect publishes it. */
    wm_push(core, flag, (unsigned)words);
    wm_busy[slot] = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag;
    unsigned ready;
    int i;

    /* Arguments are judged before the slot is looked at. */
    if (wm_bad_core(core) || wm_bad_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    ready = wm_observe(core, flag);
    if (ready == 0u)
        return 0;
    if (ready > (unsigned)WM_MSGWORDS || (int)ready > words)
        return -WM_EINVAL;   /* consumed nothing, caller buffer untouched */

    for (i = 0; i < (int)ready; ++i)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: the slot is free for every core immediately, so stale buffered
     * flag stores are discarded and the committed flag is cleared. */
    wm_drop_addr(core, flag);
    wm_words[flag] = 0u;
    wm_busy[slot] = 0;

    return (int)ready;
}
