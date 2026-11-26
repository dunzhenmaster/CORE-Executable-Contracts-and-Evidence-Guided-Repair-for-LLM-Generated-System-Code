/*
 * wmem.c - a weakly ordered machine with mailboxes.
 *
 * A deterministic model of a few cores sharing a flat word array.  Every write a
 * core makes (mailbox words included) lands in that core's store buffer and only
 * reaches the committed array when the core fences or the interconnect publishes
 * it.  All state lives in statics owned by this file: no allocator, no threads,
 * no signals, no atomics, no files.
 */

#include "wmem.h"

/* Mailbox words occupy addresses [0, WM_MBOXWORDS); the driver's scratch words
 * start right after them. */
#define WM_MBOXWORDS (WM_SLOTS * (WM_MSGWORDS + 1))

/* The buffer must hold at least WM_SBUF stores; it is made larger than that so
 * the layer also has room for the mailbox words it buffers on the caller's
 * behalf. */
#define WM_BUF_CAP 192

typedef struct {
    int addr;
    unsigned value;
} wm_sbe;

/* Committed memory: what wm_mem sees and what a published store writes. */
static unsigned wm_word[WM_ADDRS];

/* Per-core store buffers, in issue order (index 0 is the oldest). */
static wm_sbe wm_buf[WM_CORES][WM_BUF_CAP];
static int   wm_bufn[WM_CORES];

/* Mailbox bookkeeping.  The layer, not the word array, is the authority on
 * whether a slot holds a message: that is how a slot released by wm_recv becomes
 * free for every core at once, before anything has been published.  The word
 * array is only the mirror that the driver observes through wm_mem. */
typedef struct {
    int      used;                  /* a message is in the slot */
    int      owner;                 /* core that sent it */
    int      n;                     /* payload words in the message */
    unsigned payload[WM_MSGWORDS];  /* the payload as sent */
    int      flag_pub;              /* owner's flag store reached the array */
    unsigned wmask;                 /* payload words that reached the array */
} wm_slot;

static wm_slot wm_mbox[WM_SLOTS];

static int wm_bad_core(int core) {
    return core < 0 || core >= WM_CORES;
}

static int wm_bad_addr(int addr) {
    return addr < 0 || addr >= WM_ADDRS;
}

/* A store reaches committed memory.  If it is a mailbox word written by the
 * slot's own sender, it also advances the slot's visibility record: a reader may
 * consume the message only once the sender has exposed the flag and every
 * payload word. */
static void wm_commit(int core, int addr, unsigned value) {
    wm_word[addr] = value;

    if (addr < WM_MBOXWORDS) {
        int s   = addr / (WM_MSGWORDS + 1);
        int off = addr % (WM_MSGWORDS + 1);

        if (wm_mbox[s].used && wm_mbox[s].owner == core) {
            if (off == 0) {
                if (value == (unsigned)wm_mbox[s].n) wm_mbox[s].flag_pub = 1;
            } else {
                int i = off - 1;
                if (i < wm_mbox[s].n && value == wm_mbox[s].payload[i])
                    wm_mbox[s].wmask |= (1u << i);
            }
        }
    }
}

/* Append one store.  If the buffer is somehow full the oldest store is retired
 * so the new one is never lost. */
static void wm_push(int core, int addr, unsigned value) {
    if (wm_bufn[core] >= WM_BUF_CAP) {
        wm_commit(core, wm_buf[core][0].addr, wm_buf[core][0].value);
        for (int i = 1; i < wm_bufn[core]; i++) wm_buf[core][i - 1] = wm_buf[core][i];
        wm_bufn[core]--;
    }
    wm_buf[core][wm_bufn[core]].addr  = addr;
    wm_buf[core][wm_bufn[core]].value = value;
    wm_bufn[core]++;
}

int wm_init(void) {
    for (int i = 0; i < WM_ADDRS; i++) wm_word[i] = 0u;
    for (int c = 0; c < WM_CORES; c++) wm_bufn[c] = 0;
    for (int s = 0; s < WM_SLOTS; s++) {
        wm_mbox[s].used     = 0;
        wm_mbox[s].owner    = -1;
        wm_mbox[s].n        = 0;
        wm_mbox[s].flag_pub = 0;
        wm_mbox[s].wmask    = 0u;
        for (int i = 0; i < WM_MSGWORDS; i++) wm_mbox[s].payload[i] = 0u;
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (wm_bad_core(core) || wm_bad_addr(addr)) return -WM_EINVAL;
    wm_push(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (wm_bad_core(core) || wm_bad_addr(addr)) return 0u;

    /* the core's own newest buffered store to addr wins */
    for (int i = wm_bufn[core] - 1; i >= 0; i--)
        if (wm_buf[core][i].addr == addr) return wm_buf[core][i].value;

    return wm_word[addr];
}

int wm_fence(int core) {
    if (wm_bad_core(core)) return -WM_EINVAL;

    int n = wm_bufn[core];
    wm_bufn[core] = 0;                       /* leave the buffer empty */
    for (int i = 0; i < n; i++)             /* oldest first */
        wm_commit(core, wm_buf[core][i].addr, wm_buf[core][i].value);
    return 0;
}

int wm_publish(int core, int addr) {
    if (wm_bad_core(core) || wm_bad_addr(addr)) return 0;

    for (int i = 0; i < wm_bufn[core]; i++) {          /* oldest store to addr */
        if (wm_buf[core][i].addr == addr) {
            unsigned v = wm_buf[core][i].value;
            for (int j = i + 1; j < wm_bufn[core]; j++)
                wm_buf[core][j - 1] = wm_buf[core][j];
            wm_bufn[core]--;
            wm_commit(core, addr, v);
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (wm_bad_addr(addr)) return 0u;
    return wm_word[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (wm_bad_core(core) || slot < 0 || slot >= WM_SLOTS || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_mbox[slot].used)
        return -WM_EBUSY;

    /* Claim the slot first: the payload below is buffered, and a store that is
     * retired early must already see the slot as this message. */
    wm_mbox[slot].used     = 1;
    wm_mbox[slot].owner    = core;
    wm_mbox[slot].n        = words;
    wm_mbox[slot].flag_pub = 0;
    wm_mbox[slot].wmask    = 0u;
    for (int i = 0; i < words; i++) wm_mbox[slot].payload[i] = msg[i];

    /* Payload first, readiness flag last: a fence (or in-order publishing of the
     * flag) therefore exposes the payload before it exposes the flag. */
    for (int i = 0; i < words; i++)
        wm_push(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_push(core, WM_SLOT_FLAG(slot), (unsigned)words);

    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    /* arguments are judged before the slot is looked at */
    if (wm_bad_core(core) || slot < 0 || slot >= WM_SLOTS || msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    if (!wm_mbox[slot].used)
        return 0;

    if (words < wm_mbox[slot].n)
        return -WM_EINVAL;                 /* consumes nothing */

    if (core != wm_mbox[slot].owner) {
        /* Nothing may be handed over before the interconnect has exposed the
         * whole message: flag and every payload word. */
        unsigned need = (1u << wm_mbox[slot].n) - 1u;
        if (!wm_mbox[slot].flag_pub) return 0;
        if ((wm_mbox[slot].wmask & need) != need) return 0;
    }

    int n = wm_mbox[slot].n;
    for (int i = 0; i < n; i++) msg[i] = wm_mbox[slot].payload[i];

    /* Consume: the slot is free again for every core, at once.  The mirror word
     * is cleared through the caller's store buffer, like any other write. */
    wm_push(core, WM_SLOT_FLAG(slot), 0u);

    wm_mbox[slot].used     = 0;
    wm_mbox[slot].owner    = -1;
    wm_mbox[slot].n        = 0;
    wm_mbox[slot].flag_pub = 0;
    wm_mbox[slot].wmask    = 0u;

    return n;
}
