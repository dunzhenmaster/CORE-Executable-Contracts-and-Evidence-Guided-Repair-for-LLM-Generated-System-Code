#!/usr/bin/env python3
"""Build the single flat results.csv required by the task.

60 rows: 20 A0 + 20 A1 + 20 A2 (A2 rows for units that needed no repair mirror
the A1 result and are marked as unchanged).
"""
import csv
import json
from pathlib import Path

BATCH = Path(__file__).resolve().parent
MODEL = "new-provider-2/glm-5.3-flash"
PANEL = "new-provider-2--glm-5.3-flash--max"
ARMS = ["baseline", "contract", "contract+repair"]


def read(path):
    with path.open(newline="") as fh:
        return list(csv.DictReader(fh))


def main():
    a01 = read(BATCH / "results_A0_A1.csv")
    a2 = read(BATCH / "results_A2.csv") if (BATCH / "results_A2.csv").exists() else []
    by = {(r["task"], int(r["replicate"]), r["arm"]): r for r in a01}
    by2 = {(r["task"], int(r["replicate"])): r for r in a2}
    roots = {}
    m = json.loads((BATCH / "MANIFEST.json").read_text())
    for e in m.get("A2_entries", []):
        roots[(e["task"], int(e["replicate"]))] = e.get("root_cause", "")

    rows = []
    for task in ("allocator", "syscall", "concurrency", "capability"):
        for rep in range(1, 6):
            for arm in ARMS:
                key = (task, rep, arm)
                if arm in ("baseline", "contract"):
                    r = by[key]
                    rows.append({
                        "model": MODEL, "task": task, "arm": arm, "replicate": rep,
                        "attempt": r["attempt"], "artifact_sha256": r["artifact_sha256"],
                        "visible": r["visible"], "hidden": r["hidden"],
                        "seeds_clean": r["seeds_clean"], "probe": r["probe"],
                        "asan": r["asan"], "final": r["final_status"],
                        "hidden_fails": r["hidden_fails"], "probe_fails": r["probe_fails"],
                        "repaired": "false", "repair_status": "n/a",
                        "repair_root_cause": "",
                    })
                else:
                    r2 = by2.get((task, rep))
                    r1 = by[(task, rep, "contract")]
                    if r2:
                        rows.append({
                            "model": MODEL, "task": task, "arm": arm, "replicate": rep,
                            "attempt": r2["attempt"], "artifact_sha256": r2["artifact_sha256"],
                            "visible": r2["visible"], "hidden": r2["hidden"],
                            "seeds_clean": r2["seeds_clean"], "probe": r2["probe"],
                            "asan": r2["asan"], "final": r2["final_status"],
                            "hidden_fails": r2["hidden_fails"], "probe_fails": r2["probe_fails"],
                            "repaired": "true",
                            "repair_status": "root_cause_fix" if r2["final_status"] == "PASS" else "no_fix",
                            "repair_root_cause": roots.get((task, rep), ""),
                        })
                    else:
                        rows.append({
                            "model": MODEL, "task": task, "arm": arm, "replicate": rep,
                            "attempt": r1["attempt"], "artifact_sha256": r1["artifact_sha256"],
                            "visible": r1["visible"], "hidden": r1["hidden"],
                            "seeds_clean": r1["seeds_clean"], "probe": r1["probe"],
                            "asan": r1["asan"], "final": r1["final_status"],
                            "hidden_fails": r1["hidden_fails"], "probe_fails": r1["probe_fails"],
                            "repaired": "false", "repair_status": "no_repair_needed",
                            "repair_root_cause": "",
                        })
    out = BATCH / "results.csv"
    with out.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(rows[0]))
        w.writeheader(); w.writerows(rows)
    print(f"wrote {out} ({len(rows)} rows)")
    for arm in ARMS:
        n = sum(1 for r in rows if r["arm"] == arm and r["final"] == "PASS")
        print(f"{arm}: {n}/20 PASS")


if __name__ == "__main__":
    main()
