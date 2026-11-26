/*
 * Deterministic weakly ordered machine with mailboxes (see contract.md / wmem.h).
 *
 * All machine state lives in fixed tables owned by this module:
 *   - wm_committed[]     the committed memory words (what the driver sees via
 *                        wm_mem)
 *   - wm_buf[][]         one FIFO store buffer per core, in issue order
 *
 * Every machine word write performed by this module goes through a core's store
 * buffer: there is no unbuffered write.  A buffered store becomes visible to the
 * other cores only once it is published (wm_fence, wm_publish, or the ordering
 * step inside wm_send/wm_recv).  Nothing here writes committed memory directly,
 * allocates, creates threads, uses signals or synchronisation primitives.
 *
 * The one ordering mechanism of the machine is publication.  Hence:
 *   wm_send orders the payload before the readiness flag by publishing the
 *   payload stores while the flag is still only buffered; whatever the driver
 *   does afterwards (flag first, payload first, flag only) a core that observes
 *   the ready flag must observe the complete payload.
 *   wm_recv clears the slot through its own store buffer and publishes the
 *   clear, so the slot is free for every core the moment wm_recv returns.
 */

#include "wmem.h"

#define WM_BUF_CAP 256   /* comfortably above WM_SBUF for a conforming driver */

typedef struct {
    int addr;
    unsigned value;
} wm_pending_store;

static unsigned wm_committed[WM_ADDRS];
static wm_pending_store wm_buf[WM_CORES][WM_BUF_CAP];
static int wm_buf_count[WM_CORES];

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

/* Append a store to `core`'s buffer, in issue order. */
static void wm_buf_push(int core, int addr, unsigned value)
{
    int n = wm_buf_count[core];

    if (n >= WM_BUF_CAP) {
        /* Unreachable for a driver that respects WM_SBUF; keep the newest
         * store by retiring the oldest one. */
        wm_committed[wm_buf[core][0].addr] = wm_buf[core][0].value;
        for (int i = 1; i < n; i++)
            wm_buf[core][i - 1] = wm_buf[core][i];
        n--;
    }

    wm_buf[core][n].addr = addr;
    wm_buf[core][n].value = value;
    wm_buf_count[core] = n + 1;
}

static void wm_buf_drop(int core, int idx)
{
    int n = wm_buf_count[core];

    for (int i = idx + 1; i < n; i++)
        wm_buf[core][i - 1] = wm_buf[core][i];
    wm_buf_count[core] = n - 1;
}

/* Publish the oldest buffered store of `core` to `addr`.  Returns 1 if one was
 * published (and removes it from the buffer), 0 otherwise.  Validity of the
 * arguments is the caller's responsibility; bad values simply publish nothing.
 */
static int wm_publish_one(int core, int addr)
{
    int n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;

    n = wm_buf_count[core];
    for (int i = 0; i < n; i++) {
        if (wm_buf[core][i].addr == addr) {
            wm_committed[addr] = wm_buf[core][i].value;
            wm_buf_drop(core, i);
            return 1;
        }
    }

    return 0;
}

/* Publish every buffered store of `core` to `addr`, oldest first. */
static void wm_publish_addr(int core, int addr)
{
    while (wm_publish_one(core, addr))
        ;
}

/* What `core` observes at `addr`: its newest buffered store to that address,
 * otherwise the committed value.  Arguments must be valid. */
static unsigned wm_observe(int core, int addr)
{
    for (int i = wm_buf_count[core] - 1; i >= 0; i--)
        if (wm_buf[core][i].addr == addr)
            return wm_buf[core][i].value;
    return wm_committed[addr];
}

int wm_init(void)
{
    for (int a = 0; a < WM_ADDRS; a++)
        wm_committed[a] = 0u;

    for (int c = 0; c < WM_CORES; c++) {
        wm_buf_count[c] = 0;
        for (int i = 0; i < WM_BUF_CAP; i++) {
            wm_buf[c][i].addr = 0;
            wm_buf[c][i].value = 0u;
        }
    }

    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;             /* nothing enters the buffer */

    wm_buf_push(core, addr, value);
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
    if (!wm_core_ok(core))
        return -WM_EINVAL;

    /* Publish in issue order: same address twice keeps the issue order, so the
     * last value written wins, as with an in-order drain of the buffer. */
    for (int i = 0; i < wm_buf_count[core]; i++)
        wm_committed[wm_buf[core][i].addr] = wm_buf[core][i].value;
    wm_buf_count[core] = 0;

    return 0;
}

int wm_publish(int core, int addr)
{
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
    int flag_addr;

    if (!wm_core_ok(core) || !wm_slot_ok(slot) || !wm_words_ok(words) ||
        msg == NULL)
        return -WM_EINVAL;

    flag_addr = WM_SLOT_FLAG(slot);

    /* Hard rule: never send successfully while this core already observes the
     * slot as ready.  Nothing has been buffered yet, so no word changes. */
    if (wm_observe(core, flag_addr) != 0u)
        return -WM_EBUSY;

    /* Payload first, through this core's own store buffer. */
    for (int i = 0; i < words; i++)
        wm_buf_push(core, WM_SLOT_WORD(slot, i), msg[i]);

    /* Publish the payload now, while the readiness flag is not even buffered
     * yet: payload-before-ready is then a property of the machine state, not
     * of the order in which the interconnect later advances. */
    for (int i = 0; i < words; i++)
        wm_publish_addr(core, WM_SLOT_WORD(slot, i));

    /* Only the readiness flag is still offered through the buffer. */
    wm_buf_push(core, flag_addr, (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned payload[WM_MSGWORDS];
    unsigned ready;
    int flag_addr;
    int len;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL ||
        !wm_words_ok(words))
        return -WM_EINVAL;

    flag_addr = WM_SLOT_FLAG(slot);
    ready = wm_observe(core, flag_addr);

    if (ready == 0u)
        return 0;                      /* free: caller's buffer untouched */

    if (ready > (unsigned)words)
        return -WM_EINVAL;             /* too small: consume nothing */

    len = (int)ready;

    /* The slot's words in memory are the message: report what this core
     * observes (own buffer plus committed memory), never a private copy. */
    for (int i = 0; i < len; i++)
        payload[i] = wm_observe(core, WM_SLOT_WORD(slot, i));
    for (int i = 0; i < len; i++)
        msg[i] = payload[i];

    /* Consume: clear the flag through this core's store buffer and publish the
     * clear, so the slot is free for every core - including a sender that has
     * not fenced. */
    wm_buf_push(core, flag_addr, 0u);
    wm_publish_addr(core, flag_addr);

    return len;
}
