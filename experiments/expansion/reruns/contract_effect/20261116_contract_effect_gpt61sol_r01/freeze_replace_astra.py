#!/usr/bin/env python3
"""2026-11-17: freeze and verify the 3 sol replacement units.

Runs the exact same four-gate verification as verify_gpt_contract.py (imported,
not reimplemented) on only the 3 replacement units, surgically replaces their
rows in results_A0_A1.csv (the other 37 rows stay byte-stable), and reruns the
4 reference positive controls.
"""
from __future__ import annotations

import csv
import importlib.util
import json
from pathlib import Path

BATCH = Path(__file__).resolve().parent
REPLACED = {("allocator", "baseline", 1), ("allocator", "contract", 1),
            ("syscall", "baseline", 1)}

spec = importlib.util.spec_from_file_location("vgc", BATCH / "verify_gpt_contract.py")
vgc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vgc)


def main() -> int:
    matrix = json.loads((BATCH / "units_matrix.json").read_text())
    targets = [u for u in matrix
               if (u["task"], u["arm"], u["run"]) in REPLACED]
    assert len(targets) == 3, len(targets)

    new_rows = []
    for u in targets:
        src = Path(u["dir"]) / u["impl"]
        if not src.is_file():
            raise SystemExit(f"missing generated artifact: {src}")
        # leakage re-scan of the finished workspace
        for p in Path(u["dir"]).rglob("*"):
            if p.is_file() and any(k in p.name.lower()
                                   for k in ("hidden", "probe", "reference", "variant")):
                raise SystemExit(f"possible leakage file in workspace: {p}")
        row = vgc.verify_unit(
            u["task"], u["arm"], u["run"],
            {"source": u["source"], "gen_model": u["gen_model"],
             "notes": u.get("workspace_notes", "")},
            src)
        new_rows.append(row)
        print(f"{u['task']:<12}{u['arm']:<10}r{u['run']}  "
              f"visible={row['visible']:<6} hidden={row['hidden']:<6} "
              f"seeds={row['seeds_clean']}/20 probe={str(row['probe']):<6} "
              f"asan={row['asan']:<8} final={row['final']}")

    # positive controls (instrument sanity)
    controls = [vgc.verify_unit(c["task"], "control", 1,
                                {"source": "reference-control", "gen_model": "reference"},
                                c["file"], control=True) for c in vgc.controls()]
    for c in controls:
        assert c["final"] == "PASS", f"control failed: {c['task']} {c['final']}"
    print("reference controls: 4/4 PASS")

    # surgical row replacement in results_A0_A1.csv
    table = BATCH / "results_A0_A1.csv"
    with table.open(newline="") as fh:
        reader = csv.DictReader(fh)
        fieldnames = reader.fieldnames
        old_rows = list(reader)
    idx = {(r["task"], r["arm"], int(r["replicate"])): i for i, r in enumerate(old_rows)}
    for r in new_rows:
        key = (r["task"], r["arm"], int(r["replicate"]))
        old_rows[idx[key]] = {k: r.get(k, "") for k in fieldnames}
    with table.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=fieldnames)
        w.writeheader()
        w.writerows(old_rows)
    print(f"patched {table} (3 rows replaced, 37 untouched)")

    # late-write check: frozen sha must equal gen-workspace sha
    for u in targets:
        src = Path(u["dir"]) / u["impl"]
        frozen = (BATCH / "units" / vgc.PANEL / u["task"] / u["arm"]
                  / f"replicate-{u['run']:02d}" / "attempt-01" / u["impl"])
        assert vgc.sha(src) == vgc.sha(frozen), u
    print("late-write check: 3/3 frozen sha match generation workspace")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
