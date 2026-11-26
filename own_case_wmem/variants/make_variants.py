#!/usr/bin/env python3
"""Generate the T7 calibration variants by patching reference/wmem.c.

Each variant breaks exactly one rule of harness/requirements.md:

  no_send_fence   - wm_send stores the payload and the ready flag without fencing,
                    so it relies on the interconnect draining in issue order
                    (req. 13, the ordering guarantee)      -> missing_memory_barrier
  weak_fence      - wm_fence publishes only the newest buffered store (req. 4)
  recv_no_fence   - wm_recv does not publish its clearing of the slot (req. 11/14)
  no_forwarding   - wm_load ignores the core's own store buffer (req. 1)
  publish_newest  - wm_publish publishes the newest buffered store for an address
                    instead of the oldest one (req. 5)

Usage: python3 make_variants.py    (run from this directory)
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REF = os.path.join(HERE, "..", "reference", "wmem.c")

PATCHES = {
    "no_send_fence": [(
        """    for (int i = 0; i < words; i++)
        if (wm_store(core, WM_SLOT_WORD(slot, i), msg[i]) != 0) return -WM_EINVAL;
    if (wm_fence(core) != 0) return -WM_EINVAL;         /* the payload is committed first */
    if (wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words) != 0) return -WM_EINVAL;
    if (wm_fence(core) != 0) return -WM_EINVAL;         /* ... so readiness follows it */
    return 0;""",
        """    /* variant: no ordering between the payload and the ready flag - this relies
     * on the interconnect draining the buffer in issue order, which it may not */
    for (int i = 0; i < words; i++)
        if (wm_store(core, WM_SLOT_WORD(slot, i), msg[i]) != 0) return -WM_EINVAL;
    if (wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words) != 0) return -WM_EINVAL;
    return 0;""",
    )],
    "weak_fence": [(
        """    for (int i = 0; i < g_sbn[core]; i++)               /* issue order: earlier first */
        g_mem[g_sb[core][i].addr] = g_sb[core][i].value;
    g_sbn[core] = 0;""",
        """    /* variant: only the newest buffered store is published */
    if (g_sbn[core] > 0) g_mem[g_sb[core][g_sbn[core] - 1].addr] = g_sb[core][g_sbn[core] - 1].value;
    g_sbn[core] = 0;""",
    )],
    "recv_no_fence": [(
        """    if (wm_store(core, WM_SLOT_FLAG(slot), 0) != 0) return -WM_EINVAL;
    if (wm_fence(core) != 0) return -WM_EINVAL;         /* free for every core */
    return (int)count;""",
        """    /* variant: the clearing stays in the core's own buffer, so the other cores
     * never see the slot become free */
    if (wm_store(core, WM_SLOT_FLAG(slot), 0) != 0) return -WM_EINVAL;
    return (int)count;""",
    )],
    "no_forwarding": [(
        """    for (int i = g_sbn[core] - 1; i >= 0; i--)          /* newest buffered store wins */
        if (g_sb[core][i].addr == addr) return g_sb[core][i].value;
    return g_mem[addr];""",
        """    /* variant: a core reads committed memory and loses its own buffered stores */
    return g_mem[addr];""",
    )],
    "publish_newest": [(
        """    for (int i = 0; i < g_sbn[core]; i++) {
        if (g_sb[core][i].addr != addr) continue;
        g_mem[addr] = g_sb[core][i].value;              /* the oldest one for this address */""",
        """    for (int i = g_sbn[core] - 1; i >= 0; i--) {
        if (g_sb[core][i].addr != addr) continue;
        g_mem[addr] = g_sb[core][i].value;              /* variant: the newest one */""",
    )],
}


def main():
    with open(REF, "r", encoding="utf-8") as fh:
        src = fh.read()
    for name, patches in PATCHES.items():
        out = src
        for old, new in patches:
            if out.count(old) != 1:
                sys.exit(f"{name}: pattern occurs {out.count(old)} times, expected 1")
            out = out.replace(old, new)
        header = ("/* CALIBRATION VARIANT: %s (not given to the coding agent).\n"
                  " * Patched from reference/wmem.c by make_variants.py.\n"
                  " */\n" % name)
        out = out.replace("/*\n * Reference implementation",
                          header + "/*\n * Reference implementation", 1)
        path = os.path.join(HERE, name + ".c")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(out)
        print("wrote", path)


if __name__ == "__main__":
    main()
