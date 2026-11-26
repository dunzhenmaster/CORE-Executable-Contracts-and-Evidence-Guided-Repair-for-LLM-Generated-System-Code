/*
 * wmem.c - a deterministic model of a weakly ordered machine with mailboxes.
 *
 * The layer owns the committed word array, one store buffer per core and the
 * mailbox bookkeeping.  Everything lives in fixed tables owned by this file:
 * no system allocator, no threads, no signals, no file system.
 *
 * Weak ordering
 * -------------
 * wm_store only appends to the calling core's store buffer.  A core sees its
 * own buffered stores (newest first); nobody else does until the store is
 * published, either by wm_fence (the whole buffer, in issue order) or by
 * wm_publish (the oldest buffered store to one address, so stores to different
 * addresses may reach memory in any order).
 *
 * Mailboxes
 * ---------
 * The only ordering guarantee the machine offers is that a store is visible
 * before another only when the core fenced between the two.  wm_send therefore
 * publishes the payload words it just buffered before it even buffers the
 * readiness word: once the readiness word can be published, the payload it
 * labels is already in memory, so the interconnect can never expose the slot as
 * ready while its payload words are still hidden in the sender's buffer and no
 * receiver can ever observe a torn message.  The readiness store itself stays
 * buffered, so a slot is not ready for the other cores until the interconnect
 * publishes it (or the sender fences).  A core that sends to itself observes
 * the readiness word in its own buffer and takes the message back at once.
 *
 * wm_recv reports the slot's words as the receiving core observes them (its own
 * store buffer and the committed memory), never a private copy: a pending
 * message that this core cannot yet see reads as a free slot (or as whatever
 * older message the words still hold).  Consuming it clears the readiness word
 * through the receiving core's buffer, and the slot is logically free for every
 * core from that moment on, even before that store is published.
 */

#include "wmem.h"

/* Accounting tables ------------------------------------------------------- */

/* A core's buffer holds at least WM_SBUF stores; the driver is told it keeps
 * its own use below that.  The cap is only a safety net. */
#define WM_SBUF_CAP 512

typedef struct {
    int      addr;
    unsigned value;
} wm_entry;

typedef struct {
    int valid;    /* a message was sent on the slot and not taken yet */
    int sender;   /* the core that sent it                            */
    int nwords;   /* payload words the message carries                */
} wm_slot;

static unsigned wm_word[WM_ADDRS];
static wm_entry  wm_sbuf[WM_CORES][WM_SBUF_CAP];
static int       wm_sbufn[WM_CORES];
static wm_slot   wm_mbox[WM_SLOTS];

/* Helpers ----------------------------------------------------------------- */

static int wm_core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int wm_addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int wm_slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* Append one buffered store to a core's buffer. */
static void wm_buffer(int core, int addr, unsigned value)
{
    int n = wm_sbufn[core];

    if (n >= WM_SBUF_CAP) {
        /* Safety net only: commit the oldest store to make room. */
        wm_word[wm_sbuf[core][0].addr] = wm_sbuf[core][0].value;
        for (int i = 1; i < n; i++)
            wm_sbuf[core][i - 1] = wm_sbuf[core][i];
        n--;
    }

    wm_sbuf[core][n].addr  = addr;
    wm_sbuf[core][n].value = value;
    wm_sbufn[core] = n + 1;
}

/* Publish the `k` stores a core issued last, in the order they were issued,
 * leaving whatever the core buffered before them buffered. */
static void wm_publish_tail(int core, int k)
{
    int n = wm_sbufn[core];

    if (k > n)
        k = n;
    for (int i = n - k; i < n; i++)
        wm_word[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbufn[core] = n - k;
}

/* Is some store to `addr` still sitting in `core`'s buffer? */
static int wm_buffered(int core, int addr)
{
    for (int i = 0; i < wm_sbufn[core]; i++)
        if (wm_sbuf[core][i].addr == addr)
            return 1;
    return 0;
}

/* What `core` observes at `addr`: its own newest buffered store to it,
 * otherwise the committed value. */
static unsigned wm_observe(int core, int addr)
{
    for (int i = wm_sbufn[core] - 1; i >= 0; i--)
        if (wm_sbuf[core][i].addr == addr)
            return wm_sbuf[core][i].value;
    return wm_word[addr];
}

/* Interface --------------------------------------------------------------- */

int wm_init(void)
{
    for (int a = 0; a < WM_ADDRS; a++)
        wm_word[a] = 0u;
    for (int c = 0; c < WM_CORES; c++)
        wm_sbufn[c] = 0;
    for (int s = 0; s < WM_SLOTS; s++) {
        wm_mbox[s].valid  = 0;
        wm_mbox[s].sender = 0;
        wm_mbox[s].nwords = 0;
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return -WM_EINVAL;

    wm_buffer(core, addr, value);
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

    for (int i = 0; i < wm_sbufn[core]; i++)
        wm_word[wm_sbuf[core][i].addr] = wm_sbuf[core][i].value;
    wm_sbufn[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    if (!wm_core_ok(core) || !wm_addr_ok(addr))
        return 0;

    for (int i = 0; i < wm_sbufn[core]; i++) {
        if (wm_sbuf[core][i].addr == addr) {
            wm_word[addr] = wm_sbuf[core][i].value;
            for (int j = i + 1; j < wm_sbufn[core]; j++)
                wm_sbuf[core][j - 1] = wm_sbuf[core][j];
            wm_sbufn[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_addr_ok(addr))
        return 0u;

    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* The slot's message has not been taken yet, even if this core's own
     * buffered stores still hide an older one. */
    if (wm_mbox[slot].valid)
        return -WM_EBUSY;

    /* Payload first, and published before the readiness word is even buffered:
     * a store is visible before another only when the core fenced between the
     * two, so this leaves the interconnect no way to expose the ready word
     * ahead of the payload it labels.  The driver's own buffered stores stay
     * buffered, they are not part of the message. */
    for (int i = 0; i < words; i++)
        wm_buffer(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_publish_tail(core, words);

    /* The readiness word waits in this core's buffer until the interconnect
     * publishes it, so the message is not ready for the other cores yet. */
    wm_buffer(core, WM_SLOT_FLAG(slot), (unsigned)words);

    wm_mbox[slot].valid  = 1;
    wm_mbox[slot].sender = core;
    wm_mbox[slot].nwords = words;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    if (!wm_core_ok(core) || !wm_slot_ok(slot) || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    wm_slot *st = &wm_mbox[slot];

    /* Arguments are judged before the slot is looked at: a pending message that
     * does not fit the caller's buffer is refused and consumes nothing, also
     * when this core still sees the slot as free. */
    if (st->valid && st->nwords > words)
        return -WM_EINVAL;
    if (!st->valid)
        return 0;

    /* Ready for this core as soon as it observes the readiness word the sender
     * wrote.  For a core other than the sender that also means the send's
     * readiness store has been published, i.e. the message really is in the
     * slot's words in memory and not only in the sender's buffer. */
    int flag = WM_SLOT_FLAG(slot);
    if ((int)wm_observe(core, flag) != st->nwords)
        return 0;
    if (core != st->sender && wm_buffered(st->sender, flag))
        return 0;

    /* The payload the receiver observes is the payload that was sent, whole:
     * wm_send published it before the readiness word existed. */
    unsigned take[WM_MSGWORDS];
    for (int i = 0; i < st->nwords; i++)
        take[i] = wm_observe(core, WM_SLOT_WORD(slot, i));
    for (int i = 0; i < st->nwords; i++)
        msg[i] = take[i];

    /* Consume it.  The slot is free for every core from here on; the store that
     * clears the readiness word in memory is buffered like any other write and
     * reaches memory when this core fences or the interconnect publishes it. */
    int n = st->nwords;
    st->valid = 0;
    wm_buffer(core, flag, 0u);
    return n;
}
