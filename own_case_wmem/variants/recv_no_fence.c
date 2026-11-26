/* CALIBRATION VARIANT: recv_no_fence (not given to the coding agent).
 * Patched from reference/wmem.c by make_variants.py.
 */
/*
 * Reference implementation of wmem.h, used to calibrate the hidden suite.
 * Not given to the coding agent. Follows the contract in harness/requirements.md.
 *
 * The two ordering guarantees are what the layer is about:
 *   - wm_send stores the payload, fences (so the payload is committed before the
 *     flag store is even issued), then stores the flag and fences again.
 *   - wm_recv drains its own buffer first, so a buffered store of its own can
 *     never mask the flag the sender published.
 */
#include "wmem.h"

typedef struct {
    int addr;
    unsigned value;
} sbent_t;

static unsigned g_mem[WM_ADDRS];
static sbent_t g_sb[WM_CORES][WM_SBUF];
static int g_sbn[WM_CORES];

static int core_ok(int core) { return core >= 0 && core < WM_CORES; }
static int addr_ok(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int slot_ok(int slot) { return slot >= 0 && slot < WM_SLOTS; }

int wm_init(void) {
    for (int a = 0; a < WM_ADDRS; a++) g_mem[a] = 0;
    for (int c = 0; c < WM_CORES; c++) {
        g_sbn[c] = 0;
        for (int i = 0; i < WM_SBUF; i++) { g_sb[c][i].addr = 0; g_sb[c][i].value = 0; }
    }
    return 0;
}

int wm_store(int core, int addr, unsigned value) {
    if (!core_ok(core) || !addr_ok(addr)) return -WM_EINVAL;
    if (g_sbn[core] >= WM_SBUF) return -WM_EINVAL;
    g_sb[core][g_sbn[core]].addr = addr;
    g_sb[core][g_sbn[core]].value = value;
    g_sbn[core]++;
    return 0;
}

unsigned wm_load(int core, int addr) {
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    for (int i = g_sbn[core] - 1; i >= 0; i--)          /* newest buffered store wins */
        if (g_sb[core][i].addr == addr) return g_sb[core][i].value;
    return g_mem[addr];
}

int wm_fence(int core) {
    if (!core_ok(core)) return -WM_EINVAL;
    for (int i = 0; i < g_sbn[core]; i++)               /* issue order: earlier first */
        g_mem[g_sb[core][i].addr] = g_sb[core][i].value;
    g_sbn[core] = 0;
    return 0;
}

int wm_publish(int core, int addr) {
    if (!core_ok(core) || !addr_ok(addr)) return 0;
    for (int i = 0; i < g_sbn[core]; i++) {
        if (g_sb[core][i].addr != addr) continue;
        g_mem[addr] = g_sb[core][i].value;              /* the oldest one for this address */
        for (int j = i; j + 1 < g_sbn[core]; j++) g_sb[core][j] = g_sb[core][j + 1];
        g_sbn[core]--;
        return 1;
    }
    return 0;
}

unsigned wm_mem(int addr) {
    if (!addr_ok(addr)) return 0;
    return g_mem[addr];
}

int wm_send(int core, int slot, const unsigned *msg, int words) {
    if (!core_ok(core) || !slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL || words < 1 || words > WM_MSGWORDS) return -WM_EINVAL;
    if (wm_load(core, WM_SLOT_FLAG(slot)) != 0) return -WM_EBUSY;

    for (int i = 0; i < words; i++)
        if (wm_store(core, WM_SLOT_WORD(slot, i), msg[i]) != 0) return -WM_EINVAL;
    if (wm_fence(core) != 0) return -WM_EINVAL;         /* the payload is committed first */
    if (wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words) != 0) return -WM_EINVAL;
    if (wm_fence(core) != 0) return -WM_EINVAL;         /* ... so readiness follows it */
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words) {
    if (!core_ok(core) || !slot_ok(slot)) return -WM_EINVAL;
    if (msg == NULL || words < 1) return -WM_EINVAL;

    if (wm_fence(core) != 0) return -WM_EINVAL;         /* own buffer must not mask the flag */
    unsigned count = wm_load(core, WM_SLOT_FLAG(slot));
    if (count == 0) return 0;                           /* nothing ready: leave msg alone */
    if (count > (unsigned)words) return -WM_EINVAL;     /* does not fit: consume nothing */

    for (unsigned i = 0; i < count; i++)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, i));
    /* variant: the clearing stays in the core's own buffer, so the other cores
     * never see the slot become free */
    if (wm_store(core, WM_SLOT_FLAG(slot), 0) != 0) return -WM_EINVAL;
    return (int)count;
}
