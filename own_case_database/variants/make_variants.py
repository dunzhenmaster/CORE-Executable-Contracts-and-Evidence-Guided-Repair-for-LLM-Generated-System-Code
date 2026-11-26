#!/usr/bin/env python3
"""Generate single-point broken variants of the T14 reference implementation.

Each variant compiles, passes the visible test, and is meant to be caught by the
hidden suite (and, for most, by a named probe). Variants are derived from
reference/db.c by literal replacement; the script asserts each patch applies
exactly once.
"""
from __future__ import annotations

import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "reference", "db.c")

VARIANTS = {
    "rollback_noop": (
        """    s->active = 0;
    s->nops = 0;
    return 0;
}
""",
        """    /* variant: rollback leaves the transaction active */
    return 0;
}
""",
    ),
    "recovery_no_checksum": (
        "        if (rd32(e + 36) != entry_sum(e)) break;\n",
        "        (void)entry_sum(e); /* variant: accept a bad checksum */\n",
    ),
    "delete_ignored": (
        """        } else {
            table_del(s->recs, &s->nrec, ops[i].key);
        }
""",
        """        } else {
            /* variant: deletes are staged but never applied */
        }
""",
    ),
    "staged_get_hidden": (
        "    for (i = s->nops - 1; i >= 0; i--) {\n",
        "    for (i = -1; i >= 0; i--) { /* variant: never read the staged list */\n",
    ),
    "next_txn_from_seq": (
        "    s->next_txn = max_txn + 1u;\n",
        "    s->next_txn = s->seq + 1u; /* variant: ignores an uncommitted tail */\n",
    ),
}


def main() -> None:
    with open(SRC, "r", encoding="utf-8") as f:
        source = f.read()
    for name, (old, new) in VARIANTS.items():
        assert source.count(old) == 1, (name, source.count(old))
        outdir = os.path.join(ROOT, "variants", name)
        os.makedirs(outdir, exist_ok=True)
        with open(os.path.join(outdir, "db.c"), "w", encoding="utf-8") as f:
            f.write(source.replace(old, new, 1))
        print("wrote", os.path.join(outdir, "db.c"))


if __name__ == "__main__":
    main()
