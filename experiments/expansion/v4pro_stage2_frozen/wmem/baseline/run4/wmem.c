#include "wmem.h"

/*
 * Weakly ordered machine with mailboxes - implementation.
 *
 * All state lives in fixed static tables: the committed memory and one store
 * buffer per core (fixed arrays with fill counts). No system allocator, no
 * threads, no signals, no atomics, no I/O.
 *
 * Mailbox protocol: wm_send buffers the payload words and then the ready
 * flag, and publishes exactly those stores in issue order before returning,
 * so the flag can never become visible to another core before the payload
 * (the interconnect is free to reorder, so the layer does the ordering
 * itself). wm_recv observes the slot words through the receiving core's
 * view (buffer + committed memory), copies the payload, and publishes a
 * flag of 0 so the slot is free for every core.
 */

/* A core's buffer holds at least WM_SBUF stores; give it headroom for the
 * transient stores wm_send / wm_recv append before publishing them. */
#define SBUF_CAP 128

static unsigned mem[WM_ADDRS];

static int sbuf_addr[WM_CORES][SBUF_CAP];
static unsigned sbuf_val[WM_CORES][SBUF_CAP];
static int sbuf_n[WM_CORES];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

int wm_init(void) {
    int i;
    for (i = 0; i < WM_ADDRS; i++) mem[i] = 0;
    for (i = 0; i < WM_CORES; i++) sbuf_n[i] = 0;
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    if (sbuf_n[core] >= SBUF_CAP) return 0; /* conforming drivers stay below WM_SBUF */
    sbuf_addr[core][sbuf_n[core]] = addr;
    sbuf_val[core][sbuf_n[core]] = value;
    sbuf_n[core]++;
    return 0;
}

unsigned wm_load(int core, int addr) {
    int i;
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    for (i = sbuf_n[core] - 1; i >= 0; i--) {
        if (sbuf_addr[core][i] == addr) return sbuf_val[core][i];
    }
    return mem[addr];
}

int wm_fence(int core) {
    int i;
    if (!core_ok(core)) return -WM_EINVAL;
    for (i = 0; i < sbuf_n[core]; i++)
        mem[sbuf_addr[core][i]] = sbuf_val[core][i];
    sbuf_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    int i, j;
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    for (i = 0; i < sbuf_n[core]; i++) {
        if (sbuf_addr[core][i] == addr) {
            mem[addr] = sbuf_val[core][i];
            for (j = i; j + 1 < sbuf_n[core]; j++) {
                sbuf_addr[core][j] = sbuf_addr[core][j + 1];
                sbuf_val[core][j] = sbuf_val[core][j + 1];
            }
            sbuf_n[core]--;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0;
    return mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    int i, start;
    if (!core_ok(core) || !slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (wm_mem(WM_SLOT_FLAG(slot)) != 0) return -WM_EBUSY;

    start = sbuf_n[core];
    /* Buffer the payload words first and the ready flag last. */
    for (i = 0; i < words; i++)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);

    /* Publish exactly the stores just buffered, in issue order, so the flag
     * can never become visible before the payload. Older stores (the
     * driver's) stay in the buffer. */
    for (i = start; i < sbuf_n[core]; i++)
        mem[sbuf_addr[core][i]] = sbuf_val[core][i];
    sbuf_n[core] = start;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    int i;
    unsigned flag;
    if (!core_ok(core) || !slot_ok(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    flag = wm_load(core, WM_SLOT_FLAG(slot));
    if (flag == 0) return 0;
    if ((int)flag > words) return -WM_EINVAL;
    for (i = 0; i < (int)flag; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    /* Consume: free the slot for every core by publishing flag = 0. */
    sbuf_addr[core][sbuf_n[core]] = WM_SLOT_FLAG(slot);
    sbuf_val[core][sbuf_n[core]] = 0;
    sbuf_n[core]++;
    mem[WM_SLOT_FLAG(slot)] = 0;
    sbuf_n[core]--;
    return (int)flag;
}
