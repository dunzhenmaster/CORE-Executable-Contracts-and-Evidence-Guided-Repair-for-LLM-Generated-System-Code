#include "wmem.h"

/*
 * Implementation notes
 * --------------------
 * Every write a core makes goes into that core's fixed-size store buffer and is
 * committed to the word array only when it is published.  Nothing is ever
 * written straight into the array on behalf of a core except the free marker a
 * successful wm_recv lays down, which has to be visible to *every* core the
 * moment the message is consumed.
 *
 * A message is buffered as: payload word 0 .. n-1, and the flag word last.
 * The interconnect may publish a buffer in any order, so publishing the flag on
 * its own would expose a length whose payload is still uncommitted.  To keep a
 * message atomic wm_publish() first commits that core's pending payload stores
 * of the slot (the ones issued before the flag) and only then the flag itself.
 * wm_fence() publishes in issue order, which has the same effect.  A receiver
 * can therefore never observe a non-zero flag before the whole payload of that
 * message is committed, and it never needs a private copy of a message: it
 * reads exactly what it observes in the slot's words.
 */

#define WM_SBUF_CAP 512  /* > WM_SBUF, plus room for the layer's own stores */

typedef struct {
    int addr;
    unsigned value;
} wm_entry;

typedef struct {
    wm_entry e[WM_SBUF_CAP];
    int n;
} wm_sbuf;

static unsigned wm_word[WM_ADDRS];
static wm_sbuf wm_buf[WM_CORES];

static int wm_good_core(int core)
{
    return core >= 0 && core < WM_CORES;
}

static int wm_good_addr(int addr)
{
    return addr >= 0 && addr < WM_ADDRS;
}

/* Commit entry `idx` of the buffer to memory and drop it from the buffer. */
static void wm_commit(wm_sbuf *b, int idx)
{
    int i;

    wm_word[b->e[idx].addr] = b->e[idx].value;
    for (i = idx; i + 1 < b->n; ++i)
        b->e[i] = b->e[i + 1];
    b->n--;
}

/* Buffer a store at the tail. */
static void wm_push(int core, int addr, unsigned value)
{
    wm_sbuf *b = &wm_buf[core];

    if (b->n >= WM_SBUF_CAP)  /* cannot happen while the driver stays bounded */
        wm_commit(b, 0);
    b->e[b->n].addr = addr;
    b->e[b->n].value = value;
    b->n++;
}

/* What `core` observes at `addr`: its newest buffered store, else memory. */
static unsigned wm_sload(int core, int addr)
{
    wm_sbuf *b = &wm_buf[core];
    int i;

    for (i = b->n - 1; i >= 0; --i)
        if (b->e[i].addr == addr)
            return b->e[i].value;
    return wm_word[addr];
}

/* Index of the oldest buffered store to `addr`, or -1. */
static int wm_oldest(wm_sbuf *b, int addr)
{
    int i;

    for (i = 0; i < b->n; ++i)
        if (b->e[i].addr == addr)
            return i;
    return -1;
}

/* Drop every buffered store to `addr` (obsolete traffic for a freed slot). */
static void wm_drop(wm_sbuf *b, int addr)
{
    int i;

    for (i = b->n - 1; i >= 0; --i)
        if (b->e[i].addr == addr) {
            int j;
            for (j = i; j + 1 < b->n; ++j)
                b->e[j] = b->e[j + 1];
            b->n--;
        }
}

static int wm_flag_slot(int addr)
{
    int s;

    for (s = 0; s < WM_SLOTS; ++s)
        if (WM_SLOT_FLAG(s) == addr)
            return s;
    return -1;
}

static int wm_is_payload(int slot, int addr)
{
    int i;

    for (i = 0; i < WM_MSGWORDS; ++i)
        if (WM_SLOT_WORD(slot, i) == addr)
            return 1;
    return 0;
}

int wm_init(void)
{
    int c, a;

    for (a = 0; a < WM_ADDRS; ++a)
        wm_word[a] = 0u;
    for (c = 0; c < WM_CORES; ++c)
        wm_buf[c].n = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_good_core(core) || !wm_good_addr(addr))
        return -WM_EINVAL;
    wm_push(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_good_core(core) || !wm_good_addr(addr))
        return 0u;
    return wm_sload(core, addr);
}

int wm_fence(int core)
{
    wm_sbuf *b;

    if (!wm_good_core(core))
        return -WM_EINVAL;
    b = &wm_buf[core];
    while (b->n > 0)
        wm_commit(b, 0);
    return 0;
}

int wm_publish(int core, int addr)
{
    wm_sbuf *b;
    int k, slot;

    if (!wm_good_core(core) || !wm_good_addr(addr))
        return 0;
    b = &wm_buf[core];
    k = wm_oldest(b, addr);
    if (k < 0)
        return 0;

    /* Publishing a slot's flag must not expose it before the payload it
     * announces.  Drain that core's pending payload stores of the slot
     * (issued before the flag) in issue order, then the flag. */
    slot = wm_flag_slot(addr);
    if (slot >= 0) {
        int i = 0;
        while (i < k) {
            if (wm_is_payload(slot, b->e[i].addr)) {
                wm_commit(b, i);
                k--;
            } else {
                ++i;
            }
        }
    }

    wm_commit(b, k);
    return 1;
}

unsigned wm_mem(int addr)
{
    if (!wm_good_addr(addr))
        return 0u;
    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, i;

    if (!wm_good_core(core))
        return -WM_EINVAL;
    if (slot < 0 || slot >= WM_SLOTS)
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    if (wm_sload(core, flag) != 0u)  /* a message is still there */
        return -WM_EBUSY;

    for (i = 0; i < words; ++i)
        wm_push(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_push(core, flag, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    wm_sbuf *b;
    unsigned n, i;
    int flag;

    if (!wm_good_core(core))
        return -WM_EINVAL;
    if (slot < 0 || slot >= WM_SLOTS)
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    n = wm_sload(core, flag);
    if (n == 0u)
        return 0;
    if (n > (unsigned)WM_MSGWORDS)
        return -WM_EINVAL;
    if ((int)n > words)
        return -WM_EINVAL;

    for (i = 0u; i < n; ++i)
        msg[i] = wm_sload(core, WM_SLOT_WORD(slot, (int)i));

    /* Consume: the slot must be free for every core, not only for us, so the
     * free marker is committed now (through the buffer, then published). The
     * caller's own obsolete flag traffic for this slot is discarded. */
    b = &wm_buf[core];
    wm_drop(b, flag);
    wm_word[flag] = 0u;

    return (int)n;
}
