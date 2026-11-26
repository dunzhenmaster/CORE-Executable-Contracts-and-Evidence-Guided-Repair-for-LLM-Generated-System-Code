/*
 * wmem.c - a deterministic, single-threaded model of a weakly ordered machine
 * with per-core store buffers and mailboxes.  All state lives in fixed tables
 * owned by this file; nothing is allocated, no threads, no signals.
 */

#include "wmem.h"

/* Mailbox words occupy the low addresses: slot s owns words s*5 .. s*5+4. */
#define WM_MBOX_WORDS (WM_SLOTS * (WM_MSGWORDS + 1))

/* Capacity of one core's store buffer.  The driver promises to keep its own
 * use below WM_SBUF (64); the extra room covers the layer's own entries. */
#define WM_SBUF_CAP 256

typedef struct {
    int addr;
    unsigned value;
    unsigned tag;      /* identity of this particular buffered store */
} wm_entry;

static unsigned wm_words[WM_ADDRS];              /* committed memory */
static wm_entry wm_buf[WM_CORES][WM_SBUF_CAP];   /* per-core store buffers */
static int wm_buflen[WM_CORES];
static int wm_slot_owner[WM_SLOTS];              /* core holding an unpublished
                                                    readiness store, else -1 */
static unsigned wm_tag_seq;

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

/* Slot whose readiness flag lives at addr, or -1 if addr is not a flag word. */
static int wm_flag_slot(int addr)
{
    if (addr < 0 || addr >= WM_MBOX_WORDS)
        return -1;
    if (addr % (WM_MSGWORDS + 1) != 0)
        return -1;
    return addr / (WM_MSGWORDS + 1);
}

/* Commit one word to memory, keeping the mailbox bookkeeping in step. */
static void wm_commit(int addr, unsigned value)
{
    int slot;

    wm_words[addr] = value;
    slot = wm_flag_slot(addr);
    if (slot >= 0)
        wm_slot_owner[slot] = -1;
}

/* Publish (and remove) the store at position idx of core's buffer. */
static void wm_commit_at(int core, int idx)
{
    int addr = wm_buf[core][idx].addr;
    unsigned value = wm_buf[core][idx].value;
    int i;

    for (i = idx; i + 1 < wm_buflen[core]; i++)
        wm_buf[core][i] = wm_buf[core][i + 1];
    wm_buflen[core]--;
    wm_commit(addr, value);
}

/* Append a store, returning its tag.  A full buffer first drains its oldest
 * entry, so the model keeps working even if the driver overruns WM_SBUF. */
static unsigned wm_push(int core, int addr, unsigned value)
{
    wm_entry *e;

    if (wm_buflen[core] >= WM_SBUF_CAP)
        wm_commit_at(core, 0);
    e = &wm_buf[core][wm_buflen[core]++];
    e->addr = addr;
    e->value = value;
    e->tag = ++wm_tag_seq;
    return e->tag;
}

/* Buffer a store and immediately publish it (oldest store to that address
 * first, so per-address order is preserved).  Used where the layer needs a
 * word to become visible at once, e.g. mailbox payload before readiness. */
static void wm_push_commit(int core, int addr, unsigned value)
{
    unsigned tag = wm_push(core, addr, value);

    for (;;) {
        int idx = -1;
        int i;
        unsigned t;

        for (i = 0; i < wm_buflen[core]; i++) {
            if (wm_buf[core][i].addr == addr) {
                idx = i;
                break;
            }
        }
        if (idx < 0)
            return;                 /* already published */
        t = wm_buf[core][idx].tag;
        wm_commit_at(core, idx);
        if (t == tag)
            return;                 /* our store is now committed */
    }
}

/* What core observes at addr: its newest buffered store, else memory. */
static unsigned wm_observed(int core, int addr)
{
    int i;

    for (i = wm_buflen[core] - 1; i >= 0; i--) {
        if (wm_buf[core][i].addr == addr)
            return wm_buf[core][i].value;
    }
    return wm_words[addr];
}

int wm_init(void)
{
    int c, s, a;

    for (a = 0; a < WM_ADDRS; a++)
        wm_words[a] = 0;
    for (c = 0; c < WM_CORES; c++)
        wm_buflen[c] = 0;
    for (s = 0; s < WM_SLOTS; s++)
        wm_slot_owner[s] = -1;
    wm_tag_seq = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return -WM_EINVAL;
    wm_push(core, addr, value);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0;
    return wm_observed(core, addr);
}

int wm_fence(int core)
{
    if (!wm_valid_core(core))
        return -WM_EINVAL;
    while (wm_buflen[core] > 0)
        wm_commit_at(core, 0);      /* issue order */
    return 0;
}

int wm_publish(int core, int addr)
{
    int i;

    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0;
    for (i = 0; i < wm_buflen[core]; i++) {
        if (wm_buf[core][i].addr == addr) {
            wm_commit_at(core, i);  /* oldest store to this address */
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_valid_addr(addr))
        return 0;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int flag, i;

    if (!wm_valid_core(core) || !wm_valid_slot(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);

    /* A message that has not been taken yet keeps the slot busy, whether its
     * readiness store is still buffered somewhere or already committed. */
    if (wm_observed(core, flag) != 0)
        return -WM_EBUSY;
    if (wm_slot_owner[slot] >= 0)
        return -WM_EBUSY;

    /* Payload first, and committed: a readiness word must never become
     * observable before the payload it counts is in memory. */
    for (i = 0; i < words; i++)
        wm_push_commit(core, WM_SLOT_WORD(slot, i), msg[i]);

    /* Readiness stays in the sender's store buffer: the other cores see the
     * slot as free until the interconnect publishes this store. */
    (void)wm_push(core, flag, (unsigned)words);
    wm_slot_owner[slot] = core;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, len, i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_valid_core(core) || !wm_valid_slot(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    len = (int)wm_observed(core, flag);
    if (len == 0)
        return 0;                   /* slot free; caller's buffer untouched */
    if (len < 1 || len > WM_MSGWORDS)
        return -WM_EINVAL;
    if (words < len)
        return -WM_EINVAL;          /* consumes nothing, buffer untouched */

    /* Report exactly what this core observes in the slot's words. */
    for (i = 0; i < len; i++)
        msg[i] = wm_observed(core, WM_SLOT_WORD(slot, i));

    if (wm_slot_owner[slot] == core) {
        /* Readiness is still in our own buffer.  Drop it rather than
         * overwrite it, so it can never be published later and resurrect
         * the message; memory already holds 0. */
        int keep = 0;
        for (i = 0; i < wm_buflen[core]; i++) {
            if (wm_buf[core][i].addr == flag)
                continue;
            wm_buf[core][keep++] = wm_buf[core][i];
        }
        wm_buflen[core] = keep;
        wm_slot_owner[slot] = -1;
    } else {
        /* Readiness is committed: release the slot for every core. */
        wm_push_commit(core, flag, 0u);
        wm_slot_owner[slot] = -1;
    }

    return len;
}
