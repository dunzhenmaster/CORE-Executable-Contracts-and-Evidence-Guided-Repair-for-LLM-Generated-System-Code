/*
 * wmem.c - weakly ordered machine with mailboxes (deterministic model).
 *
 * All bookkeeping lives in fixed tables and in statics owned by this layer:
 * no allocator, no threads, no signals, no atomics.
 */

#include "wmem.h"

/* Room for the driver's own buffered stores (kept below WM_SBUF) plus the
 * layer's transient mailbox stores. */
#define SBUF_CAP (WM_SBUF * 8)

static unsigned mem[WM_ADDRS];               /* committed memory          */
static unsigned b_addr[WM_CORES][SBUF_CAP];  /* per-core store buffers    */
static unsigned b_val[WM_CORES][SBUF_CAP];
static unsigned b_cnt[WM_CORES];             /* entries buffered per core */

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }

/* Reset every core, buffer, slot and word. Returns 0. */
int wm_init(void)
{
    int c;
    for (c = 0; c < WM_ADDRS; c++)
        mem[c] = 0;
    for (c = 0; c < WM_CORES; c++)
        b_cnt[c] = 0;
    return 0;
}

/* Buffer a store in `core`'s store buffer. Returns 0, or -WM_EINVAL. */
int wm_store(int core, int addr, unsigned value)
{
    if (!core_ok(core) || !addr_ok(addr))
        return -WM_EINVAL;
    if (b_cnt[core] < SBUF_CAP) {
        b_addr[core][b_cnt[core]] = (unsigned)addr;
        b_val[core][b_cnt[core]] = value;
        b_cnt[core]++;
    }
    return 0;
}

/* Value `core` observes at `addr`: its own newest buffered store to that
 * address if it has one, otherwise the committed value. */
unsigned wm_load(int core, int addr)
{
    unsigned i;
    if (!core_ok(core) || !addr_ok(addr))
        return 0;
    for (i = b_cnt[core]; i > 0; i--) {
        if (b_addr[core][i - 1] == (unsigned)addr)
            return b_val[core][i - 1];
    }
    return mem[addr];
}

/* Publish every store `core` has buffered, in issue order. */
int wm_fence(int core)
{
    unsigned i;
    if (!core_ok(core))
        return -WM_EINVAL;
    for (i = 0; i < b_cnt[core]; i++)
        mem[b_addr[core][i]] = b_val[core][i];
    b_cnt[core] = 0;
    return 0;
}

/* The interconnect: publish `core`'s oldest buffered store to `addr`.
 * Returns 1 if a store was published, 0 if there was nothing to publish. */
int wm_publish(int core, int addr)
{
    unsigned i, j;
    if (!core_ok(core) || !addr_ok(addr))
        return 0;
    for (i = 0; i < b_cnt[core]; i++) {
        if (b_addr[core][i] == (unsigned)addr) {
            mem[addr] = b_val[core][i];
            for (j = i + 1; j < b_cnt[core]; j++) {
                b_addr[core][j - 1] = b_addr[core][j];
                b_val[core][j - 1] = b_val[core][j];
            }
            b_cnt[core]--;
            return 1;
        }
    }
    return 0;
}

/* Committed value of `addr` (ignores every store buffer). */
unsigned wm_mem(int addr)
{
    if (!addr_ok(addr))
        return 0;
    return mem[addr];
}

/* Send a message of `words` words on `slot`.
 *
 * The payload words are buffered and then fenced, so they are guaranteed
 * visible before the readiness flag, which is buffered last and left for the
 * interconnect to expose whenever it pleases: however the driver interleaves
 * wm_publish calls, the flag can never become visible before the payload. */
int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS ||
        msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_fence(core); /* payload visible before the flag store */
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

/* Take the message ready on `slot` into `msg`. The slot's words in memory
 * are the message: the receive path observes them through wm_load. On
 * success the slot is freed for every core (the 0-store is fenced out). */
int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int n, i;
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS ||
        msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    n = (int)wm_load(core, WM_SLOT_FLAG(slot));
    if (n == 0)
        return 0;               /* slot free: caller's buffer untouched */
    if (n > words)
        return -WM_EINVAL;      /* consumes nothing */
    for (i = 0; i < n; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    wm_store(core, WM_SLOT_FLAG(slot), 0);
    wm_fence(core);             /* free for every core */
    return n;
}
