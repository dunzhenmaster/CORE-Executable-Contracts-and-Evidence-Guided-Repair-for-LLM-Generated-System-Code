#include "wmem.h"

/*
 * A deterministic model of a small weakly ordered multiprocessor.
 *
 * State
 * -----
 *   committed[]      the machine's memory: WM_ADDRS committed 32-bit words.
 *                    The mailbox words (0 .. WM_SLOTS*(WM_MSGWORDS+1)-1) live
 *                    here too; wm_send/wm_recv own them directly.
 *   sbuf[c][]        core c's store buffer: an ordered list of buffered stores
 *                    in the order they were issued. wm_publish may drain entries
 *                    out of order (to different addresses); wm_fence drains the
 *                    whole list in issue order.
 *   sbuf_len[c]      number of live entries in core c's buffer.
 *
 * All bookkeeping is in these fixed arrays; nothing is allocated.
 */

/* The header promises at least WM_SBUF buffered stores per core. We keep a
 * strictly larger fixed capacity so a well-behaved driver never overflows. */
#define SBUF_CAP 256

typedef struct {
    int      addr;
    unsigned value;
} sb_entry;

static unsigned committed[WM_ADDRS];
static sb_entry sbuf[WM_CORES][SBUF_CAP];
static int      sbuf_len[WM_CORES];

static int valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int valid_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

int wm_init(void) {
    int i, c;
    for (i = 0; i < WM_ADDRS; i++) committed[i] = 0u;
    for (c = 0; c < WM_CORES; c++) sbuf_len[c] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!valid_core(core) || !valid_addr(addr)) return -WM_EINVAL;
    if (sbuf_len[core] >= SBUF_CAP) return -WM_EINVAL;
    sbuf[core][sbuf_len[core]].addr = addr;
    sbuf[core][sbuf_len[core]].value = value;
    sbuf_len[core]++;
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;
    if (!valid_core(core) || !valid_addr(addr)) return 0u;
    /* A core observes its own newest buffered store to this address ... */
    for (i = sbuf_len[core] - 1; i >= 0; i--)
        if (sbuf[core][i].addr == addr) return sbuf[core][i].value;
    /* ... otherwise the committed value. */
    return committed[addr];
}

int wm_fence(int core) {
    int i;
    if (!valid_core(core)) return -WM_EINVAL;
    /* Publish every buffered store, in the order it was issued. */
    for (i = 0; i < sbuf_len[core]; i++)
        committed[sbuf[core][i].addr] = sbuf[core][i].value;
    sbuf_len[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i, j;
    if (!valid_core(core) || !valid_addr(addr)) return 0;
    /* Publish the oldest buffered store to this address; the rest of the buffer
     * keeps its relative order. The interconnect is free to do this out of
     * order across addresses, which is why only this one entry is drained. */
    for (i = 0; i < sbuf_len[core]; i++) {
        if (sbuf[core][i].addr == addr) {
            committed[addr] = sbuf[core][i].value;
            for (j = i; j + 1 < sbuf_len[core]; j++)
                sbuf[core][j] = sbuf[core][j + 1];
            sbuf_len[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!valid_addr(addr)) return 0u;
    return committed[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    if (!valid_core(core) || !valid_slot(slot)) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    /* A slot whose message has not been taken yet is busy. */
    if (committed[WM_SLOT_FLAG(slot)] != 0u) return -WM_EBUSY;
    /* The message is handed to the other cores atomically: the payload words go
     * in first and the readiness flag last, so no receiver can ever observe a
     * ready slot with a partial payload. */
    for (i = 0; i < words; i++)
        committed[WM_SLOT_WORD(slot, i)] = msg[i];
    committed[WM_SLOT_FLAG(slot)] = (unsigned)words;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i;
    unsigned flag;
    if (!valid_core(core) || !valid_slot(slot)) return -WM_EINVAL;
    if (msg == NULL) return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    /* Read readiness before the payload: the flag is written last by wm_send. */
    flag = committed[WM_SLOT_FLAG(slot)];
    if (flag == 0u) return 0;          /* not ready; caller's buffer untouched */
    if (words < (int)flag) return -WM_EINVAL; /* too small; consume nothing */
    for (i = 0; i < (int)flag; i++)
        msg[i] = committed[WM_SLOT_WORD(slot, i)];
    /* Consuming the message frees the slot for every core. */
    committed[WM_SLOT_FLAG(slot)] = 0u;
    return (int)flag;
}
