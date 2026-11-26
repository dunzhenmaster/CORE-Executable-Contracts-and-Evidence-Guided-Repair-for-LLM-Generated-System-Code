/*
 * wmem.c -- a deterministic model of a weakly ordered machine with mailboxes.
 *
 * Layout
 * ------
 * The committed machine words -- the driver's observation port, wm_mem() -- live
 * in wm_words[].  Every core owns a store buffer, wm_buf[], kept in issue order.
 * The mailbox belongs to wm_send()/wm_recv(); its state lives in wm_slot[]: what
 * a slot currently carries and who sent it, whether the interconnect has exposed
 * the message yet, and how many of the message's payload stores are still lying
 * unpublished in the sender's store buffer.
 *
 * The store buffer
 * ----------------
 * wm_load() forwards: it walks the core's buffer from the newest entry to the
 * oldest and returns the first entry issued to that address, otherwise the
 * committed value.  wm_fence() retires every entry of the core, oldest first, so
 * those stores become visible in the order they were issued.  wm_publish()
 * retires one entry only -- the core's oldest buffered store to the requested
 * address -- which is what lets the interconnect expose stores to different
 * addresses in any order.
 *
 * Handing a message over
 * ----------------------
 * wm_send() buffers the payload stores first and the readiness store last, and
 * marks the readiness entry as gated on that payload.  wm_publish() may not
 * retire a gated readiness entry while any payload store of the same message is
 * still buffered: asked for the flag address it drains the message's payload
 * stores (oldest first) and only then exposes the flag.  The interconnect can
 * therefore never expose the flag before the payload it announces.  A fence
 * walks the buffer in issue order and does the same thing on its way through.
 *
 * wm_recv() is the other half.  The receiving core observes the message once the
 * interconnect has exposed it (the sending core observes its own buffered
 * stores, so it may take the message back before anything is published).  The
 * payload handed back is exactly the one the sender recorded -- the same payload
 * the store buffer carried into the machine -- so a receiver either sees nothing
 * at all or the whole message.
 */

#include "wmem.h"

/* Room for the driver's stores (it keeps its own use below WM_SBUF), plus the
 * stores wm_send()/wm_recv() issue on the core's behalf. */
#define WM_CAP 192

/* One buffered store. */
typedef struct {
    int      addr;   /* machine word this store was issued to */
    unsigned value;  /* the value it will commit */
    int      send;   /* owning mailbox slot, or -1 for an ordinary store */
    int      flag;   /* 1 when this is the readiness store of that message */
} wm_entry;

typedef struct {
    wm_entry e[WM_CAP];
    int      n;      /* entries e[0 .. n-1], in issue order */
} wm_sbuf;

/* What a mailbox slot currently carries. */
typedef struct {
    int      live;                       /* sent and not taken yet */
    int      owner;                      /* core that called wm_send() */
    int      len;                        /* payload words, 1 .. WM_MSGWORDS */
    unsigned payload[WM_MSGWORDS];
    int      pending;                    /* payload stores still unpublished */
    int      exposed;                    /* interconnect exposed the readiness */
} wm_msg;

static unsigned wm_words[WM_ADDRS];
static wm_sbuf   wm_buf[WM_CORES];
static wm_msg    wm_slot[WM_SLOTS];

static int wm_core_ok(int c) { return c >= 0 && c < WM_CORES; }
static int wm_addr_ok(int a) { return a >= 0 && a < WM_ADDRS; }
static int wm_slot_ok(int s) { return s >= 0 && s < WM_SLOTS; }

static void wm_drop(int core, int idx) {
    wm_sbuf *b = &wm_buf[core];
    for (int i = idx; i + 1 < b->n; i++) b->e[i] = b->e[i + 1];
    b->n--;
}

/* Commit one buffered store to the machine and drop it from the buffer. */
static void wm_retire(int core, int idx) {
    wm_entry *e = &wm_buf[core].e[idx];
    wm_words[e->addr] = e->value;
    if (e->send >= 0) {
        if (e->flag) {
            wm_slot[e->send].exposed = 1;
        } else if (wm_slot[e->send].pending > 0) {
            wm_slot[e->send].pending--;
        }
    }
    wm_drop(core, idx);
}

/* Index of the core's oldest buffered store to addr, or -1. */
static int wm_oldest(int core, int addr) {
    wm_sbuf *b = &wm_buf[core];
    for (int i = 0; i < b->n; i++) {
        if (b->e[i].addr == addr) return i;
    }
    return -1;
}

/* Buffer a store.  The driver keeps its own use below WM_SBUF, so the drain
 * below is a stall that a real core would take -- it never discards a store. */
static void wm_buffer(int core, int addr, unsigned value, int send, int flag) {
    wm_sbuf *b = &wm_buf[core];
    while (b->n >= WM_CAP) wm_retire(core, 0);
    wm_entry *e = &b->e[b->n++];
    e->addr = addr;
    e->value = value;
    e->send = send;
    e->flag = flag;
    if (send >= 0 && !flag) wm_slot[send].pending++;
}

int wm_init(void) {
    for (int a = 0; a < WM_ADDRS; a++) wm_words[a] = 0;
    for (int c = 0; c < WM_CORES; c++) wm_buf[c].n = 0;
    for (int s = 0; s < WM_SLOTS; s++) {
        wm_slot[s].live = 0;
        wm_slot[s].owner = -1;
        wm_slot[s].len = 0;
        wm_slot[s].pending = 0;
        wm_slot[s].exposed = 0;
        for (int i = 0; i < WM_MSGWORDS; i++) wm_slot[s].payload[i] = 0;
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return -WM_EINVAL;
    wm_buffer(core, addr, value, -1, 0);
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    /* newest first: a core sees its own last store to the word */
    for (int i = wm_buf[core].n - 1; i >= 0; i--) {
        if (wm_buf[core].e[i].addr == addr) return wm_buf[core].e[i].value;
    }
    return wm_words[addr];
}

int wm_fence(int core) {
    if (!wm_core_ok(core)) return -WM_EINVAL;
    /* every buffered store, in the order it was issued */
    int n = wm_buf[core].n;
    for (int i = 0; i < n; i++) {
        wm_entry *e = &wm_buf[core].e[i];
        wm_words[e->addr] = e->value;
        if (e->send >= 0) {
            if (e->flag) {
                wm_slot[e->send].exposed = 1;
            } else if (wm_slot[e->send].pending > 0) {
                wm_slot[e->send].pending--;
            }
        }
    }
    wm_buf[core].n = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    if (!wm_core_ok(core) || !wm_addr_ok(addr)) return 0;
    int idx = wm_oldest(core, addr);
    if (idx < 0) return 0;
    wm_entry *e = &wm_buf[core].e[idx];

    if (e->flag && e->send >= 0 && wm_slot[e->send].pending > 0) {
        /* A readiness store may not be exposed before the message it announces:
         * drain this message's payload stores, oldest first, and expose the
         * flag afterwards. */
        int send = e->send;
        for (int i = 0; i < wm_buf[core].n; ) {
            wm_entry *p = &wm_buf[core].e[i];
            if (p->send == send && !p->flag) wm_retire(core, i);
            else i++;
        }
        idx = wm_oldest(core, addr);
        if (idx < 0) return 0;
    }

    wm_retire(core, idx);
    return 1;
}

unsigned wm_mem(int addr) {
    if (!wm_addr_ok(addr)) return 0;
    return wm_words[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (!wm_core_ok(core)) return -WM_EINVAL;
    if (!wm_slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (wm_slot[slot].live) return -WM_EBUSY;

    wm_slot[slot].owner = core;
    wm_slot[slot].len = words;
    wm_slot[slot].pending = 0;
    wm_slot[slot].exposed = 0;

    /* payload first, readiness last: that is the arrangement the interconnect
     * is not allowed to reorder */
    for (int i = 0; i < words; i++) {
        wm_slot[slot].payload[i] = msg[i];
        wm_buffer(core, WM_SLOT_WORD(slot, i), msg[i], slot, 0);
    }
    wm_buffer(core, WM_SLOT_FLAG(slot), (unsigned)words, slot, 1);
    wm_slot[slot].live = 1;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    if (!wm_core_ok(core)) return -WM_EINVAL;
    if (!wm_slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;

    wm_msg *m = &wm_slot[slot];
    if (!m->live) return 0;

    if (core == m->owner) {
        /* a core observes its own buffered stores: it may take back the message
         * it just handed to the mailbox */
    } else if (!m->exposed || m->pending > 0) {
        /* nothing (or not all of it) has reached this core yet */
        return 0;
    }

    if (words < m->len) return -WM_EINVAL;  /* judged before anything is taken */

    for (int i = 0; i < m->len; i++) msg[i] = m->payload[i];
    int n = m->len;

    m->live = 0;
    m->owner = -1;
    m->len = 0;
    m->pending = 0;
    m->exposed = 0;

    /* the slot is free for every core now; the readiness word goes back to 0
     * through this core's store buffer like any other write */
    wm_buffer(core, WM_SLOT_FLAG(slot), 0u, -1, 0);
    return n;
}
