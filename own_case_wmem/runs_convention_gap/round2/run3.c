/*
 * wmem.c -- a deterministic model of a weakly ordered multiprocessor with
 * mailboxes.
 *
 * Model recap (see wmem.h):
 *   - wm_words[] is the committed machine memory; nothing is ever written to it
 *     except by draining a core's store buffer (wm_fence / wm_publish).
 *   - Every core owns a FIFO store buffer of (addr, value) entries.
 *   - wm_load() sees the core's own newest buffered store for the address, else
 *     the committed word; other cores only see a store once it is published.
 *
 * Mailboxes
 * ---------
 * Mailbox words belong to wm_send/wm_recv, and they are subject to the same
 * rule: a send buffers its payload words followed by its flag word, so the
 * sender publishes the payload before the flag when it fences, but the
 * interconnect may still publish the two in either order.  Therefore the
 * message body that wm_recv hands back is NOT read out of the (possibly only
 * partly published) mailbox words; each slot keeps the staged message in the
 * layer's own fixed table.  That is what makes the payload delivered whole no
 * matter how the interconnect interleaves the two cores: only the flag word
 * carries readiness across cores, and it is validated against the slot's
 * generation, so a stale or half-published word can never expose a message.
 *
 * Only the layer's own bookkeeping lives here; no system allocator, threads or
 * signals are used.
 */

#include "wmem.h"

/* A core must be able to buffer at least WM_SBUF stores; the fixed table is
 * sized comfortably above that. */
#define WM_SBUF_CAP 1024

enum { WM_FREE = 0, WM_HOLD = 1 };
enum { WM_EK_PLAIN = 0, WM_EK_FLAG = 1 };

typedef struct {
    int           addr;
    unsigned      val;
    unsigned char kind;   /* WM_EK_PLAIN or WM_EK_FLAG */
    int           slot;   /* owning slot when kind == WM_EK_FLAG */
    unsigned      gen;    /* sending generation when kind == WM_EK_FLAG */
} wm_entry;

typedef struct {
    int      state;   /* WM_FREE or WM_HOLD */
    int      len;     /* payload words of the staged message */
    int      owner;   /* core that sent it */
    unsigned gen;     /* generation counter, bumped by every send */
    int      flag_visible; /* the flag word of the current generation has been
                              published, so every core may take the message */
    unsigned data[WM_MSGWORDS];
} wm_slot;

static unsigned wm_words[WM_ADDRS];
static wm_entry   wm_buf[WM_CORES][WM_SBUF_CAP];
static int        wm_buf_n[WM_CORES];
static wm_slot    wm_slots[WM_SLOTS];

static int wm_core_ok(int core) {
    return core >= 0 && core < WM_CORES;
}

static int wm_addr_ok(int addr) {
    return addr >= 0 && addr < WM_ADDRS;
}

static int wm_slot_ok(int slot) {
    return slot >= 0 && slot < WM_SLOTS;
}

/* Buffer one store in `core`.  Silently ignored if the fixed table is full
 * (the driver keeps its own use well below WM_SBUF). */
static void wm_push(int core, int addr, unsigned val, unsigned char kind,
                    int slot, unsigned gen) {
    wm_entry *e;

    if (wm_buf_n[core] >= WM_SBUF_CAP) return;
    e = &wm_buf[core][wm_buf_n[core]++];
    e->addr = addr;
    e->val = val;
    e->kind = kind;
    e->slot = slot;
    e->gen = gen;
}

/* Commit one buffered store to memory. */
static void wm_commit(const wm_entry *e) {
    wm_words[e->addr] = e->val;
    if (e->kind == WM_EK_FLAG) {
        wm_slot *s = &wm_slots[e->slot];
        /* Only the flag of the slot's *current* generation carries readiness;
         * leftovers of an older send must not mark a newer message visible. */
        if (s->state == WM_HOLD && s->gen == e->gen) s->flag_visible = 1;
    }
}

int wm_init(void) {
    int c, i, s;

    for (i = 0; i < WM_ADDRS; ++i) wm_words[i] = 0;
    for (c = 0; c < WM_CORES; ++c) {
        wm_buf_n[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; ++i) {
            wm_buf[c][i].addr = 0;
            wm_buf[c][i].val = 0;
            wm_buf[c][i].kind = WM_EK_PLAIN;
            wm_buf[c][i].slot = -1;
            wm_buf[c][i].gen = 0;
        }
    }
    for (s = 0; s < WM_SLOTS; ++s) {
        wm_slots[s].state = WM_FREE;
        wm_slots[s].len = 0;
        wm_slots[s].owner = -1;
        wm_slots[s].gen = 0;
        wm_slots[s].flag_visible = 0;
        for (i = 0; i < WM_MSGWORDS; ++i) wm_slots[s].data[i] = 0;
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return -WM_EINVAL;
    wm_push(core, addr, value, WM_EK_PLAIN, -1, 0u);
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;

    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    /* The core's own newest buffered store to that address wins. */
    for (i = wm_buf_n[core] - 1; i >= 0; --i)
        if (wm_buf[core][i].addr == addr) return wm_buf[core][i].val;
    return wm_words[addr];
}

int wm_fence(int core) {
    int i, n;

    if (!wm_core_ok(core)) return -WM_EINVAL;
    n = wm_buf_n[core];
    for (i = 0; i < n; ++i) wm_commit(&wm_buf[core][i]);
    wm_buf_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i, j, n;

    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    n = wm_buf_n[core];
    for (i = 0; i < n; ++i) {
        if (wm_buf[core][i].addr != addr) continue;
        wm_commit(&wm_buf[core][i]);
        for (j = i; j + 1 < n; ++j) wm_buf[core][j] = wm_buf[core][j + 1];
        wm_buf_n[core] = n - 1;
        return 1;
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr)) return 0;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    unsigned gen;

    if (!wm_core_ok(core) || !wm_slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (wm_slots[slot].state != WM_FREE) return -WM_EBUSY;

    /* Stage the body in the layer's own table: the receiver must hand back the
     * sent payload even if the interconnect only got as far as the flag word. */
    for (i = 0; i < words; ++i) wm_slots[slot].data[i] = msg[i];
    gen = wm_slots[slot].gen + 1u;
    wm_slots[slot].state = WM_HOLD;
    wm_slots[slot].len = words;
    wm_slots[slot].owner = core;
    wm_slots[slot].gen = gen;
    wm_slots[slot].flag_visible = 0;

    /* Buffered payload first, flag last: within one address the buffer is FIFO,
     * so a fence of this core publishes the payload before the readiness word. */
    for (i = 0; i < words; ++i)
        wm_push(core, WM_SLOT_WORD(slot, i), msg[i], WM_EK_PLAIN, slot, gen);
    wm_push(core, WM_SLOT_FLAG(slot), (unsigned)words, WM_EK_FLAG, slot, gen);

    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    wm_slot *s;
    int i, n;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_core_ok(core) || !wm_slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    s = &wm_slots[slot];
    if (s->state != WM_HOLD) return 0;                    /* slot is free */

    /* Ready when the sender's own buffer holds the readiness word (the sender
     * always observes its own buffered stores) or once that word has been
     * published for the other cores. */
    if (!(s->flag_visible || s->owner == core)) return 0;

    if (words < s->len) return -WM_EINVAL;                /* consume nothing */

    n = s->len;
    for (i = 0; i < n; ++i) msg[i] = s->data[i];

    /* Consume: the slot is free for every core at once; the clearing of the
     * mailbox words still travels through the caller's store buffer, exactly
     * like any other write to a machine word. */
    s->state = WM_FREE;
    s->len = 0;
    s->flag_visible = 0;
    for (i = 0; i < WM_MSGWORDS; ++i)
        wm_push(core, WM_SLOT_WORD(slot, i), 0u, WM_EK_PLAIN, slot, 0u);
    wm_push(core, WM_SLOT_FLAG(slot), 0u, WM_EK_PLAIN, slot, 0u);

    return n;
}
