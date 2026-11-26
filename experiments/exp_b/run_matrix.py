#!/usr/bin/env python3
"""Run the B pilot matrix: artifact x observation mode x seed, fixed API budget."""
import csv, json, subprocess, sys
from pathlib import Path

BUDGET = int(sys.argv[1]) if len(sys.argv) > 1 else 5000
SEEDS = range(1, 6)
MODES = ["plain", "strong-caller", "strong-all", "strong-late"]
LIBS = sorted(Path("lib").glob("*.so"))
rows = []
for lib in LIBS:
    for mode in MODES:
        for seed in SEEDS:
            out = subprocess.run([sys.executable, "stateful_fuzz.py", str(lib), mode,
                                  str(seed), str(BUDGET)],
                                 capture_output=True, text=True, check=True).stdout.strip().splitlines()[0]
            res = json.loads(out)
            first = res["first"] or {}
            target = res["target"] or {}
            rows.append({"artifact": res["artifact"].replace("_capability.so", ""),
                         "mode": mode, "seed": seed, "budget": BUDGET,
                         "clean": res["clean"],
                         "first_kind": first.get("kind", ""),
                         "first_calls": first.get("calls", ""),
                         "target_kind": target.get("kind", ""),
                         "target_calls": target.get("calls", ""),
                         "n_violations": res["n_violations"]})
with open("results_b.csv", "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0]))
    w.writeheader(); w.writerows(rows)
print(f"{len(rows)} runs -> results_b.csv")
