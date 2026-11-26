#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes.
 *
 * All bookkeeping lives in fixed static tables: the committed word array and
 * one per-core store buffer (FIFO of issued stores).  No system allocator,
 * no threads, no signals, no atomics.
 */

#define SBUF_CAP 1024 /* per-core buffered stores; at least WM_SBUF */

static unsigned mem[WM_ADDRS];
static int sb_addr[WM_CORES][SBUF_CAP];
static unsigned sb_val[WM_CORES][SBUF_CAP];
static int sb_cnt[WM_CORES];

int wm_init(void) {
    int a;
    for (a = 0; a < WM_ADDRS; a++) mem[a] = 0u;
    for (a = 0; a < WM_CORES; a++) sb_cnt[a] = 0;
    return 0;
}

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }

int wm_store(int core, int addr, unsigned value) {
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    if (sb_cnt[core] < SBUF_CAP) {
        sb_addr[core][sb_cnt[core]] = addr;
        sb_val[core][sb_cnt[core]] = value;
        sb_cnt[core]++;
    }
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;
    if (!core_ok(core) || !addr_ok(addr)) return 0u;
    /* Store-to-load forwarding: the newest buffered store to addr wins. */
    for (i = sb_cnt[core] - 1; i >= 0; i--)
        if (sb_addr[core][i] == addr) return sb_val[core][i];
    return mem[addr];
}

int wm_fence(int core) {
    int i;
    if (!core_ok(core)) return -WM_EINVAL;
    for (i = 0; i < sb_cnt[core]; i++)
        mem[sb_addr[core][i]] = sb_val[core][i];
    sb_cnt[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i, j;
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    /* The interconnect publishes the OLDEST buffered store to addr. */
    for (i = 0; i < sb_cnt[core]; i++) {
        if (sb_addr[core][i] == addr) {
            mem[addr] = sb_val[core][i];
            for (j = i + 1; j < sb_cnt[core]; j++) {
                sb_addr[core][j - 1] = sb_addr[core][j];
                sb_val[core][j - 1] = sb_val[core][j];
            }
            sb_cnt[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0u;
    return mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i;
    unsigned flag;
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS ||
        words < 1 || words > WM_MSGWORDS || msg == NULL)
        return -WM_EINVAL;
    /* Busy when this core observes the slot ready: change nothing at all. */
    flag = wm_load(core, WM_SLOT_FLAG(slot));
    if (flag != 0u) return -WM_EBUSY;
    /* Buffer the payload stores, then publish every buffered store to each
     * payload word, so the payload is committed before the flag store even
     * enters the buffer.  Whatever the interconnect exposes afterwards, a
     * core that sees the slot ready sees the complete payload. */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    for (i = 0; i < words; i++)
        while (wm_publish(core, WM_SLOT_WORD(slot, i)) != 0) {
        }
    /* The readiness store stays in the buffer: only a publish makes the slot
     * ready for the other cores. */
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i;
    unsigned flag;
    /* Arguments are judged before the slot is looked at. */
    if (!core_ok(core) || slot < 0 || slot >= WM_SLOTS ||
        msg == NULL || words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    flag = wm_load(core, WM_SLOT_FLAG(slot));
    if (flag == 0u) return 0; /* free slot: caller's buffer untouched */
    if (flag > (unsigned)words) return -WM_EINVAL; /* consume nothing */
    /* The words in the slot are the message, as this core observes them. */
    for (i = 0; i < (int)flag; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    /* Consume: make the slot free for every core by committing flag = 0. */
    wm_store(core, WM_SLOT_FLAG(slot), 0u);
    while (wm_publish(core, WM_SLOT_FLAG(slot)) != 0) {
    }
    return (int)flag;
}
