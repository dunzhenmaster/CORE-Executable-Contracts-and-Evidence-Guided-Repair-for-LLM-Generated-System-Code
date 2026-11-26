#!/usr/bin/env python3
"""Verify selected panels early, while the rest of the batch is still generating."""

from __future__ import annotations

import csv
import sys
from pathlib import Path

BATCH = Path(__file__).resolve().parent
sys.path.insert(0, str(BATCH))

import verify_rerun as V  # noqa: E402


def main(argv: list[str]) -> int:
    wanted = set(argv[1:])
    if not wanted:
        print("usage: verify_panels.py <panel> [panel ...]", file=sys.stderr)
        return 2
    rows = []
    for panel, suite_name, header, source_name in V.PANELS:
        if panel not in wanted:
            continue
        for rep in range(1, 6):
            row = V.verify_unit(panel, suite_name, header, source_name, rep)
            rows.append(row)
            print(f"{panel} run{rep}: {row['final_status']} "
                  f"(visible={row['visible_ok']}, hidden={row['hidden_ok']}, "
                  f"seeds={row['hidden_seed_ok']}, probe={row['probe_ok']}, "
                  f"asan={row['asan_ok']})", flush=True)
    out = BATCH / f"results_partial_{'_'.join(sorted(wanted))}.csv"
    with out.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        writer.writeheader()
        writer.writerows(rows)
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
