/*
 * wmem.c - a deterministic model of a small weakly ordered machine with
 * mailboxes, implementing the interface declared in "wmem.h".
 *
 * State is entirely static: one committed word array, a per-core FIFO store
 * buffer, and nothing else. No allocator, no threads, no atomics, no I/O.
 *
 * The mailbox words (WM_SLOT_FLAG(s) / WM_SLOT_WORD(s,i)) live at the low
 * addresses of the same committed array that the driver observes through
 * wm_mem(), but they are owned exclusively by wm_send()/wm_recv(): those two
 * write and read the committed array directly, never through a store buffer,
 * so a message is never visible to a receiver in a partial state.
 */

#include "wmem.h"

/* Generous capacity: the contract only promises WM_SBUF, but nothing outside
 * this file can observe the difference, and the driver stays well below it. */
#define WM_SBUF_CAP 256

typedef struct {
    int      addr;
    unsigned value;
} wm_sb_entry;

static unsigned    g_mem[WM_ADDRS];                 /* committed machine words */
static wm_sb_entry g_sb[WM_CORES][WM_SBUF_CAP];     /* per-core store buffer, in issue order */
static int         g_sbn[WM_CORES];                 /* buffered store count per core */

static int wm_valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int wm_valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_valid_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Reset every core, buffer, slot and word. Returns 0. */
int wm_init(void)
{
    int c, i;

    for (i = 0; i < WM_ADDRS; i++)
        g_mem[i] = 0u;

    for (c = 0; c < WM_CORES; c++) {
        g_sbn[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            g_sb[c][i].addr  = 0;
            g_sb[c][i].value = 0u;
        }
    }
    return 0;
}

/* Buffer a store in `core`'s store buffer. Returns 0, or -WM_EINVAL. */
int wm_store(int core, int addr, unsigned value)
{
    int n;

    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return -WM_EINVAL;

    n = g_sbn[core];
    if (n >= WM_SBUF_CAP)          /* unreachable for a conforming driver */
        return -WM_EBUSY;

    g_sb[core][n].addr  = addr;
    g_sb[core][n].value = value;
    g_sbn[core] = n + 1;
    return 0;
}

/* Value `core` observes at `addr`: its own newest buffered store to that address
 * if it has one, otherwise the committed value. Returns 0 for invalid arguments. */
unsigned wm_load(int core, int addr)
{
    int i;

    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0u;

    /* store-to-load forwarding: search from the newest buffered store back */
    for (i = g_sbn[core] - 1; i >= 0; i--) {
        if (g_sb[core][i].addr == addr)
            return g_sb[core][i].value;
    }
    return g_mem[addr];
}

/* Publish every store `core` has buffered, in the order they were issued.
 * Returns 0, or -WM_EINVAL. */
int wm_fence(int core)
{
    int i, n;

    if (!wm_valid_core(core))
        return -WM_EINVAL;

    n = g_sbn[core];
    for (i = 0; i < n; i++)                       /* issue order */
        g_mem[g_sb[core][i].addr] = g_sb[core][i].value;
    g_sbn[core] = 0;
    return 0;
}

/* The interconnect: publish `core`'s oldest buffered store to `addr`.
 * Returns 1 if a store was published, 0 if there was nothing to publish. */
int wm_publish(int core, int addr)
{
    int i, n;

    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return -WM_EINVAL;

    n = g_sbn[core];
    for (i = 0; i < n; i++) {
        if (g_sb[core][i].addr == addr) {
            /* oldest buffered store to this address */
            g_mem[addr] = g_sb[core][i].value;
            /* drop entry i, preserving the relative order of the others: the
             * interconnect may pick any address, but not reorder a core. */
            for (; i + 1 < n; i++)
                g_sb[core][i] = g_sb[core][i + 1];
            g_sbn[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

/* Committed value of `addr` (ignores every store buffer). 0 if `addr` is out of
 * range. */
unsigned wm_mem(int addr)
{
    if (!wm_valid_addr(addr))
        return 0u;
    return g_mem[addr];
}

/* Send a message of `words` words on `slot`. Returns 0, or a negative -WM_* code. */
int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!wm_valid_core(core) || !wm_valid_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* A non-zero flag means a message is ready and has not been taken yet. */
    if (g_mem[WM_SLOT_FLAG(slot)] != 0u)
        return -WM_EBUSY;

    /* Write the payload first and the flag last. The flag is the readiness
     * word, so no receiver can ever observe a message whose payload is not
     * yet in place: delivery is all-or-nothing regardless of how the
     * interconnect interleaves the sender and the receiver. */
    for (i = 0; i < words; i++)
        g_mem[WM_SLOT_WORD(slot, i)] = msg[i];
    g_mem[WM_SLOT_FLAG(slot)] = (unsigned)words;
    return 0;
}

/* Take the message ready on `slot` into `msg`, which has room for `words` words.
 * Returns the message length (> 0), 0 when the slot is free, or a negative
 * -WM_* code. */
int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int i, len;

    if (!wm_valid_core(core) || !wm_valid_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    len = (int)g_mem[WM_SLOT_FLAG(slot)];
    if (len == 0)
        return 0;                     /* free: caller's buffer untouched */

    if (words < len)
        return -WM_EINVAL;            /* too small: consumes nothing */

    /* The flag was set only after the whole payload was in place, so the
     * ready message is complete. Copy it out and release the slot for every
     * core by clearing the flag (payload words are zeroed as well, so a
     * freed slot holds no residue of the taken message). */
    for (i = 0; i < len; i++)
        msg[i] = g_mem[WM_SLOT_WORD(slot, i)];

    for (i = 0; i < WM_MSGWORDS; i++)
        g_mem[WM_SLOT_WORD(slot, i)] = 0u;
    g_mem[WM_SLOT_FLAG(slot)] = 0u;   /* free for every core, not just the caller */

    return len;
}
