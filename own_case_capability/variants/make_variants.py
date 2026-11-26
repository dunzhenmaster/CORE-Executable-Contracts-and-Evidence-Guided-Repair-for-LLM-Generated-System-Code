#!/usr/bin/env python3
"""Generate the T6 calibration variants by patching reference/capability.c.

Each variant breaks exactly one contract rule (harness/requirements.md):

  escalate       - cap_grant does not check that the granted rights are a subset
                   of the caller's own rights (req. 9)   -> privilege_escape
  shallow_revoke - cap_revoke only invalidates the *direct* children, so a
                   grandchild keeps working (req. 10/11) -> security_violation
  index_handles  - handles are plain slot indices and an invalidated slot becomes
                   usable again once it is reused (req. 8) -> use_after_free
  no_rights_check- cap_read/cap_write skip the right check (req. 1/2)

Usage: python3 make_variants.py    (run from this directory)
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REF = os.path.join(HERE, "..", "reference", "capability.c")

PATCHES = {
    "escalate": [(
        """    if ((rights & ~c->rights) != 0) return -CAP_EPERM;
""",
        """    /* variant: the caller is not checked against the rights it holds */
""",
    )],
    "shallow_revoke": [(
        """                    /* mark and invalidate */
                    if (n < CAP_MAX_TASKS * CAP_MAX_CAPS) {
                        mt[n] = t;
                        mh[n] = s;
                        mg[n] = e->gen;
                        n++;
                    }
                    e->used = 0;""",
        """                    /* variant: only the *direct* children are invalidated; the
                     * children are not marked, so the sweep never reaches a
                     * grandchild */
                    e->used = 0;""",
    )],
    "index_handles": [
        (
            """        c->gen = next_gen();
        return s | (int)(c->gen << GEN_SHIFT);""",
            """        c->gen = next_gen();
        /* variant: the handle is the bare slot index */
        return s;""",
        ),
        (
            """    unsigned long long gen = ((unsigned long long)(unsigned)handle >> GEN_SHIFT) & GEN_MASK;
    cap_t *c = &g_caps[task][slot];
    if (!c->used || c->gen != gen) return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return NULL;
    if (!g_blobs[c->blob].used || g_blobs[c->blob].gen != c->blob_gen) return NULL;
    return c;""",
            """    /* variant: the slot index alone identifies the capability */
    cap_t *c = &g_caps[task][slot];
    if (!c->used) return NULL;
    if (c->blob < 0 || c->blob >= CAP_MAX_BLOBS) return NULL;
    if (!g_blobs[c->blob].used) return NULL;
    return c;""",
        ),
    ],
    "no_rights_check": [
        (
            """    if (!(c->rights & CAP_READ)) return -CAP_EPERM;
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;""",
            """    /* variant: the CAP_READ right is not required */
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (dst == NULL) return -CAP_EFAULT;""",
        ),
        (
            """    if (!(c->rights & CAP_WRITE)) return -CAP_EPERM;
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;""",
            """    /* variant: the CAP_WRITE right is not required */
    unsigned long size = g_blobs[c->blob].size;
    if (off > size || len > size - off) return -CAP_EFAULT;
    if (len == 0) return 0;
    if (src == NULL) return -CAP_EFAULT;""",
        ),
    ],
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
                  " * Patched from reference/capability.c by make_variants.py.\n"
                  " */\n" % name)
        out = out.replace("/*\n * Reference implementation",
                          header + "/*\n * Reference implementation", 1)
        path = os.path.join(HERE, name + ".c")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(out)
        print("wrote", path)


if __name__ == "__main__":
    main()
