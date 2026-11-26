#include "wmem.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* Fixed tables owned by the layer: committed memory, per-core store buffers, */
/* per-slot logical busy state, and a message-id counter. No allocator, no    */
/* threads, no atomics.                                                       */
/* ------------------------------------------------------------------------- */

#define SBUF_CAP 256 /* each core buffers at least WM_SBUF stores; we keep more */

enum entry_type {
    ET_NORMAL = 0, /* plain wm_store / recv-clearing store */
    ET_PAY    = 1, /* payload word of a message */
    ET_FLAG   = 2  /* readiness flag of a message */
};

struct entry {
    unsigned     val;
    unsigned char addr;
    unsigned char type;
    unsigned char slot;
    unsigned char pad;
    unsigned int  msgid; /* groups payload stores with their flag store */
};

struct sbuf {
    struct entry e[SBUF_CAP];
    int          n;
};

static unsigned        mem[WM_ADDRS];
static struct sbuf     bufs[WM_CORES];
static unsigned char   slot_busy[WM_SLOTS];
static unsigned int    msg_counter;

/* ------------------------------------------------------------------------- */

static void sbuf_push(int core, int addr, unsigned val, int type, int slot,
                      unsigned int msgid)
{
    struct sbuf *b = &bufs[core];
    if (b->n >= SBUF_CAP)
        return; /* capacity is sized so the driver can never get here */
    b->e[b->n].val   = val;
    b->e[b->n].addr  = (unsigned char)addr;
    b->e[b->n].type  = (unsigned char)type;
    b->e[b->n].slot  = (unsigned char)slot;
    b->e[b->n].msgid = msgid;
    b->n++;
}

static void sbuf_remove(struct sbuf *b, int idx)
{
    memmove(&b->e[idx], &b->e[idx + 1],
            (size_t)(b->n - idx - 1) * sizeof(b->e[0]));
    b->n--;
}

int wm_init(void)
{
    memset(mem, 0, sizeof(mem));
    memset(bufs, 0, sizeof(bufs));
    memset(slot_busy, 0, sizeof(slot_busy));
    msg_counter = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    if (core < 0 || core >= WM_CORES || addr < 0 || addr >= WM_ADDRS)
        return -WM_EINVAL;
    sbuf_push(core, addr, value, ET_NORMAL, 0, 0);
    return 0;
}

unsigned wm_load(int core, int addr)
{
    struct sbuf *b;
    int i;

    if (core < 0 || core >= WM_CORES || addr < 0 || addr >= WM_ADDRS)
        return 0;
    b = &bufs[core];
    for (i = b->n - 1; i >= 0; i--) {
        if (b->e[i].addr == (unsigned char)addr)
            return b->e[i].val;
    }
    return mem[addr];
}

int wm_fence(int core)
{
    struct sbuf *b;
    int i;

    if (core < 0 || core >= WM_CORES)
        return -WM_EINVAL;
    b = &bufs[core];
    for (i = 0; i < b->n; i++)
        mem[b->e[i].addr] = b->e[i].val;
    b->n = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    struct sbuf *b;
    struct entry en;
    int idx, i, j, done;
    unsigned int m;

    if (core < 0 || core >= WM_CORES || addr < 0 || addr >= WM_ADDRS)
        return 0;
    b = &bufs[core];

    /* find the oldest buffered store to `addr` */
    idx = -1;
    for (i = 0; i < b->n; i++) {
        if (b->e[i].addr == (unsigned char)addr) {
            idx = i;
            break;
        }
    }
    if (idx < 0)
        return 0;

    en = b->e[idx];

    if (en.type == ET_NORMAL) {
        mem[addr] = en.val;
        sbuf_remove(b, idx);
        return 1;
    }

    if (en.type == ET_PAY) {
        /* Never expose a payload word of a new message on top of a slot that
         * still shows a ready flag in committed memory: that would hand the
         * observer a torn message. The flag store of the new message (or a
         * fence) will bring the payloads out together. */
        if (mem[WM_SLOT_FLAG(en.slot)] != 0)
            return 0;
        mem[addr] = en.val;
        sbuf_remove(b, idx);
        return 1;
    }

    /* ET_FLAG: the interconnect must not expose the flag before the payloads
     * of the same message, so publish every remaining store of this message
     * in issue order and then the flag itself. */
    m = en.msgid;
    done = 0;
    for (i = 0; i < b->n && !done; i++) {
        if (b->e[i].msgid != m)
            continue;
        if (b->e[i].type == ET_FLAG)
            done = 1;
        mem[b->e[i].addr] = b->e[i].val;
    }
    /* remove every entry of this message from the buffer */
    j = 0;
    for (i = 0; i < b->n; i++) {
        if (b->e[i].msgid != m)
            b->e[j++] = b->e[i];
    }
    b->n = j;
    return 1;
}

unsigned wm_mem(int addr)
{
    if (addr < 0 || addr >= WM_ADDRS)
        return 0;
    return mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    unsigned int id;
    int i;

    if (core < 0 || core >= WM_CORES || slot < 0 || slot >= WM_SLOTS ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;
    if (slot_busy[slot])
        return -WM_EBUSY;

    slot_busy[slot] = 1;
    msg_counter++;
    id = msg_counter;
    if (id == 0) { /* wrap keeps 0 reserved for plain stores */
        msg_counter = 1;
        id = 1;
    }

    for (i = 0; i < words; i++)
        sbuf_push(core, WM_SLOT_WORD(slot, i), msg[i], ET_PAY, slot, id);
    sbuf_push(core, WM_SLOT_FLAG(slot), (unsigned)words, ET_FLAG, slot, id);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned f;
    int n, i;

    /* arguments are judged before the slot is looked at */
    if (core < 0 || core >= WM_CORES || slot < 0 || slot >= WM_SLOTS ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;

    f = wm_load(core, WM_SLOT_FLAG(slot));
    if (f == 0 || f > (unsigned)WM_MSGWORDS)
        return 0; /* the slot is not ready; caller's buffer is untouched */

    n = (int)f;
    if (words < n)
        return -WM_EINVAL; /* consumes nothing */

    for (i = 0; i < n; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));

    /* consume: the clearing store goes through the receiver's buffer */
    sbuf_push(core, WM_SLOT_FLAG(slot), 0, ET_NORMAL, slot, 0);
    slot_busy[slot] = 0;
    return n;
}
