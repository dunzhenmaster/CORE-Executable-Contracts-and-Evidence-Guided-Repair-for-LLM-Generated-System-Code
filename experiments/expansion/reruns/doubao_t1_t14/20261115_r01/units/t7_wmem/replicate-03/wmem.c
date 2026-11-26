#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * State (all fixed tables, no allocator, no threads):
 *   - wm_memory[]      : the committed word array (the view wm_mem reports).
 *   - per-core pool    : fixed table of buffered store entries, linked oldest ->
 *                        newest in issue order, plus a free list.
 *
 * Mailbox protocol:
 *   wm_send buffers the payload stores and then a *gated* flag store. A gated
 *   entry cannot be published until every payload entry of that send has been
 *   committed (its wait counter reaches zero). wm_publish therefore can never
 *   expose a ready slot whose payload is not fully in committed memory, while
 *   payload words may still drain in any order the interconnect chooses.
 *   wm_fence drains in issue order, so the gate is naturally satisfied by then.
 */

#define WM_POOL 256   /* WM_SBUF driver stores plus every buffered mailbox word */

typedef struct {
    int      used;
    int      addr;
    unsigned value;
    int      next;    /* newer entry in issue order, -1 at the tail */
    int      gate;    /* 1: gated mailbox flag store */
    int      wait;    /* gated flag: payload entries not yet committed */
    int      fid;     /* payload entry: pool index of its gated flag, else -1 */
} wm_entry_t;

typedef struct {
    wm_entry_t e[WM_POOL];
    int        head;       /* oldest buffered entry, -1 when empty */
    int        free_head;  /* free list head */
    int        nfree;
} wm_core_t;

static unsigned  wm_memory[WM_ADDRS];
static wm_core_t wm_cores[WM_CORES];

static int wm_valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int wm_valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }

static int wm_alloc_entry(wm_core_t *c)
{
    int id;

    if (c->nfree <= 0)
        return -1;
    id = c->free_head;
    c->free_head = c->e[id].next;
    c->nfree--;
    c->e[id].used  = 1;
    c->e[id].next  = -1;
    c->e[id].gate  = 0;
    c->e[id].wait  = 0;
    c->e[id].fid   = -1;
    return id;
}

static void wm_free_entry(wm_core_t *c, int id)
{
    c->e[id].used = 0;
    c->e[id].next = c->free_head;
    c->free_head  = id;
    c->nfree++;
}

/* Append a plain (ungated) buffered store. */
static int wm_append(wm_core_t *c, int addr, unsigned value)
{
    int id, cur;

    id = wm_alloc_entry(c);
    if (id < 0)
        return -1;
    c->e[id].addr  = addr;
    c->e[id].value = value;
    if (c->head < 0) {
        c->head = id;
        return 0;
    }
    cur = c->head;
    while (c->e[cur].next >= 0)
        cur = c->e[cur].next;
    c->e[cur].next = id;
    return 0;
}

/* What `core` observes at addr: its own newest buffered store, else committed. */
static unsigned wm_observe(int core, int addr)
{
    const wm_core_t *c = &wm_cores[core];
    int cur = c->head;
    int found = -1;

    while (cur >= 0) {
        if (c->e[cur].addr == addr)
            found = cur;           /* keep scanning: want the newest match */
        cur = c->e[cur].next;
    }
    if (found >= 0)
        return c->e[found].value;
    return wm_memory[addr];
}

/* Commit every entry from the head up to and including `upto`, in issue order. */
static void wm_drain_through(wm_core_t *c, int upto)
{
    int cur = c->head;

    while (cur >= 0) {
        wm_entry_t *e = &c->e[cur];
        int nx = e->next;
        int last = (cur == upto);

        wm_memory[e->addr] = e->value;
        wm_free_entry(c, cur);
        cur = nx;
        if (last)
            break;
    }
    c->head = cur;
}

int wm_init(void)
{
    int c, i;

    for (i = 0; i < WM_ADDRS; i++)
        wm_memory[i] = 0u;

    for (c = 0; c < WM_CORES; c++) {
        wm_core_t *core = &wm_cores[c];

        core->head = -1;
        for (i = 0; i < WM_POOL; i++) {
            core->e[i].used  = 0;
            core->e[i].addr  = 0;
            core->e[i].value = 0u;
            core->e[i].gate  = 0;
            core->e[i].wait  = 0;
            core->e[i].fid   = -1;
            core->e[i].next  = (i + 1 < WM_POOL) ? i + 1 : -1;
        }
        core->free_head = 0;
        core->nfree     = WM_POOL;
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return -WM_EINVAL;
    if (wm_append(&wm_cores[core], addr, value) < 0)
        return -WM_EINVAL;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0u;
    return wm_observe(core, addr);
}

int wm_fence(int core)
{
    wm_core_t *c;
    int cur;

    if (!wm_valid_core(core))
        return -WM_EINVAL;
    c = &wm_cores[core];
    cur = c->head;
    while (cur >= 0) {
        wm_entry_t *e = &c->e[cur];
        int nx = e->next;

        wm_memory[e->addr] = e->value;   /* issue order is preserved here */
        wm_free_entry(c, cur);
        cur = nx;
    }
    c->head = -1;
    return 0;
}

int wm_publish(int core, int addr)
{
    wm_core_t *c;
    int cur, prev;

    /* A bad core or address publishes nothing and reports 0. */
    if (!wm_valid_core(core) || !wm_valid_addr(addr))
        return 0;
    c = &wm_cores[core];
    prev = -1;
    cur  = c->head;
    while (cur >= 0) {
        wm_entry_t *e = &c->e[cur];

        if (e->addr == addr) {
            /* The oldest store to this address: a gated flag whose payload is
             * not fully committed cannot be exposed yet. */
            if (e->gate && e->wait > 0)
                return 0;
            wm_memory[addr] = e->value;
            if (prev < 0)
                c->head = e->next;
            else
                c->e[prev].next = e->next;
            if (e->fid >= 0)
                c->e[e->fid].wait--;
            wm_free_entry(c, cur);
            return 1;
        }
        prev = cur;
        cur  = e->next;
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!wm_valid_addr(addr))
        return 0u;
    return wm_memory[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    wm_core_t *c;
    int flag, i, tail, cur;
    int ids[WM_MSGWORDS + 1];
    int fid;

    if (!wm_valid_core(core) || slot < 0 || slot >= WM_SLOTS ||
        msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    c    = &wm_cores[core];
    flag = WM_SLOT_FLAG(slot);

    /* Readiness as the sender itself observes it (own buffer, then memory). */
    if (wm_observe(core, flag) != 0u)
        return -WM_EBUSY;

    /*
     * If committed memory still shows a previous message while this core
     * observes free (it consumed the message itself and the zero store is
     * still buffered), commit the buffer prefix through that zero store first.
     * Otherwise a new payload could overwrite words of the old message while
     * the old flag is still visible to other cores.
     */
    if (wm_memory[flag] != 0u) {
        int z = -1;

        cur = c->head;
        while (cur >= 0) {
            if (c->e[cur].addr == flag)
                z = cur;
            cur = c->e[cur].next;
        }
        if (z >= 0)
            wm_drain_through(c, z);
    }

    if (c->nfree < words + 1)
        return -WM_EINVAL;

    for (i = 0; i < words + 1; i++) {
        ids[i] = wm_alloc_entry(c);
        if (ids[i] < 0)
            return -WM_EINVAL;   /* unreachable: nfree was checked */
    }
    fid = ids[words];

    /* Link payload stores, then the gated readiness flag, in issue order. */
    tail = c->head;
    if (tail < 0) {
        c->head = ids[0];
    } else {
        while (c->e[tail].next >= 0)
            tail = c->e[tail].next;
        c->e[tail].next = ids[0];
    }
    for (i = 0; i < words; i++) {
        wm_entry_t *p = &c->e[ids[i]];

        p->addr  = WM_SLOT_WORD(slot, i);
        p->value = msg[i];
        p->fid   = fid;
        p->next  = (i + 1 < words) ? ids[i + 1] : fid;
    }
    {
        wm_entry_t *f = &c->e[fid];

        f->addr  = flag;
        f->value = (unsigned)words;
        f->gate  = 1;
        f->wait  = words;
        f->fid   = -1;
        f->next  = -1;
    }
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag, n, i;

    /* Arguments are judged before the slot is looked at. */
    if (!wm_valid_core(core) || slot < 0 || slot >= WM_SLOTS ||
        msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    n    = (int)wm_observe(core, flag);
    if (n == 0)
        return 0;                       /* free: caller's buffer untouched */
    if (words < n)
        return -WM_EINVAL;             /* too small: consume nothing */

    /* Report exactly what this core observes in the mailbox words. */
    for (i = 0; i < n; i++)
        msg[i] = wm_observe(core, WM_SLOT_WORD(slot, i));

    /* Consume: buffer a zero flag store; once published every core sees free. */
    if (wm_append(&wm_cores[core], flag, 0u) < 0)
        return -WM_EINVAL;
    return n;
}
