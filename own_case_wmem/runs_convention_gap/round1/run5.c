/*
 * wmem.c - a deterministic model of a small weakly ordered multiprocessor
 *          with per-core store buffers, an out-of-order interconnect and
 *          four message mailboxes.
 *
 * See wmem.h for the description of the model.  All state lives in fixed
 * tables owned by this module; no allocation, no threads, no signals.
 */

#include "wmem.h"

/* ------------------------------------------------------------------ */
/* Fixed storage                                                       */
/* ------------------------------------------------------------------ */

/* A core's store buffer holds at least WM_SBUF stores; the header forbids
 * the driver from using more.  We size the physical table a little larger
 * so an honest driver can never hit the limit. */
#define WM_SBUF_CAP (WM_SBUF * 4)

/* committed memory words (mailbox words included, scratch words too) */
static unsigned g_mem[WM_ADDRS];

/* per-core store buffer: entries in issue order */
static int      g_sb_addr[WM_CORES][WM_SBUF_CAP];
static unsigned g_sb_val [WM_CORES][WM_SBUF_CAP];
static int      g_sb_n   [WM_CORES];

/* ------------------------------------------------------------------ */
/* Argument checks                                                     */
/* ------------------------------------------------------------------ */

static int valid_core(int core) { return core >= 0 && core < WM_CORES; }
static int valid_addr(int addr) { return addr >= 0 && addr < WM_ADDRS; }
static int valid_slot(int slot) { return slot >= 0 && slot < WM_SLOTS; }

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

int wm_init(void)
{
    int c, i;
    for (i = 0; i < WM_ADDRS; i++)
        g_mem[i] = 0u;
    for (c = 0; c < WM_CORES; c++) {
        g_sb_n[c] = 0;
        for (i = 0; i < WM_SBUF_CAP; i++) {
            g_sb_addr[c][i] = 0;
            g_sb_val[c][i] = 0u;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Store buffer / memory                                               */
/* ------------------------------------------------------------------ */

int wm_store(int core, int addr, unsigned value)
{
    int n;

    if (!valid_core(core) || !valid_addr(addr))
        return -WM_EINVAL;

    n = g_sb_n[core];
    if (n >= WM_SBUF_CAP)
        return -WM_EINVAL;              /* unreachable for a conforming driver */

    g_sb_addr[core][n] = addr;
    g_sb_val[core][n]  = value;
    g_sb_n[core]       = n + 1;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    int i;

    if (!valid_core(core) || !valid_addr(addr))
        return 0u;

    /* a core observes its own newest buffered store to this address */
    for (i = g_sb_n[core] - 1; i >= 0; i--)
        if (g_sb_addr[core][i] == addr)
            return g_sb_val[core][i];

    return g_mem[addr];
}

int wm_fence(int core)
{
    int i, n;

    if (!valid_core(core))
        return -WM_EINVAL;

    /* publish every buffered store, in the order it was issued */
    n = g_sb_n[core];
    for (i = 0; i < n; i++)
        g_mem[g_sb_addr[core][i]] = g_sb_val[core][i];

    g_sb_n[core] = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    int i, n;

    if (!valid_core(core) || !valid_addr(addr))
        return 0;

    /* publish the *oldest* buffered store to this address; the interconnect
     * is free to make stores to different addresses visible in any order. */
    n = g_sb_n[core];
    for (i = 0; i < n; i++) {
        if (g_sb_addr[core][i] == addr) {
            int j;
            g_mem[addr] = g_sb_val[core][i];
            for (j = i; j < n - 1; j++) {
                g_sb_addr[core][j] = g_sb_addr[core][j + 1];
                g_sb_val[core][j]  = g_sb_val[core][j + 1];
            }
            g_sb_n[core] = n - 1;
            return 1;
        }
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    if (!valid_addr(addr))
        return 0u;
    return g_mem[addr];
}

/* ------------------------------------------------------------------ */
/* Mailboxes                                                           */
/*                                                                     */
/* A slot's readiness flag is the word WM_SLOT_FLAG(slot): 0 while free, */
/* otherwise the payload length.  A send writes the payload words first  */
/* and only then the flag (release); a recv reads the flag first and     */
/* copies exactly that many words (acquire), then clears the flag in one */
/* committed write so the slot frees for every core at once.  Because    */
/* mailbox words are committed memory, not store-buffer entries, a       */
/* receiver sees either the whole message or nothing, independent of how */
/* the interconnect interleaves the two cores.                          */
/* ------------------------------------------------------------------ */

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!valid_core(core) || !valid_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;
    if (g_mem[WM_SLOT_FLAG(slot)] != 0u)
        return -WM_EBUSY;

    /* payload first ... */
    for (i = 0; i < words; i++)
        g_mem[WM_SLOT_WORD(slot, i)] = msg[i];

    /* ... then the flag that makes the message observable */
    g_mem[WM_SLOT_FLAG(slot)] = (unsigned)words;
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    int flag;
    unsigned n, i;

    if (!valid_core(core) || !valid_slot(slot))
        return -WM_EINVAL;
    if (msg == NULL)
        return -WM_EINVAL;
    if (words < 1)
        return -WM_EINVAL;

    flag = WM_SLOT_FLAG(slot);
    n = g_mem[flag];

    if (n == 0u)
        return 0;                        /* not ready: buffer left untouched */

    if ((unsigned)words < n)
        return -WM_EINVAL;               /* too small: consumes nothing */

    for (i = 0; i < n; i++)
        msg[i] = g_mem[WM_SLOT_WORD(slot, (int)i)];

    g_mem[flag] = 0u;                    /* consume: slot free for all cores */
    return (int)n;
}
