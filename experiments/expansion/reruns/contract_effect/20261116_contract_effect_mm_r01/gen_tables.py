#!/usr/bin/env python3
"""Build units.tsv, state.tsv and pairs.csv from the frozen results and logs."""

from __future__ import annotations

import csv
import json
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
SLUG = "minimax-m3.1-flash"


def norm(unit: str) -> str:
    """Normalize 'T1/baseline/run3' to 'T1/baseline/replicate-03'."""
    parts = unit.split("/")
    if len(parts) == 3 and parts[2].startswith("run"):
        parts[2] = f"replicate-{int(parts[2][3:]):02d}"
    return "/".join(parts)


def main() -> int:
    rows = list(csv.DictReader((BATCH / "results.csv").open(newline="")))
    disp: dict[str, dict] = {}
    log = BATCH / "dispatch_log.jsonl"
    if log.is_file():
        for line in log.read_text().splitlines():
            if line.strip():
                rec = json.loads(line)
                disp[norm(rec["unit"])] = rec

    units_fields = ["unit", "model", "task", "arm", "replicate", "attempt",
                    "session_id", "artifact_path", "artifact_sha256",
                    "visible", "hidden", "seeds_clean", "probe", "asan",
                    "final", "failure_names", "repair_status", "note"]
    with (BATCH / "units.tsv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=units_fields, delimiter="\t", restval="")
        w.writeheader()
        for r in sorted(rows, key=lambda x: (x["task"], x["arm"], int(x["replicate"]))):
            unit = f"{r['task']}/{r['arm']}/replicate-{int(r['replicate']):02d}"
            d = disp.get(unit, {})
            w.writerow({
                "unit": unit, "model": r["model"], "task": r["task"], "arm": r["arm"],
                "replicate": r["replicate"], "attempt": r["attempt"],
                "session_id": d.get("session_id", ""),
                "artifact_path": r["artifact_path"],
                "artifact_sha256": r["artifact_sha256"],
                "visible": r["visible"], "hidden": r["hidden"],
                "seeds_clean": r["seeds_clean"], "probe": r["probe"], "asan": r["asan"],
                "final": r["final"], "failure_names": r["failure_names"],
                "repair_status": r.get("repair_status", ""), "note": r.get("note", ""),
            })

    with (BATCH / "state.tsv").open("w", newline="") as f:
        w = csv.writer(f, delimiter="\t")
        w.writerow(["unit", "model", "arm", "replicate", "dispatch_status",
                    "session_id", "frozen", "verified", "final", "missing"])
        for r in sorted(rows, key=lambda x: (x["task"], x["arm"], int(x["replicate"]))):
            unit = f"{r['task']}/{r['arm']}/replicate-{int(r['replicate']):02d}"
            d = disp.get(unit, {})
            w.writerow([unit, r["model"], r["arm"], r["replicate"],
                        d.get("status", ""), d.get("session_id", ""),
                        "yes" if r["artifact_path"] else "no",
                        "yes" if r["visible"] else "no", r["final"],
                        "yes" if r["final"] == "missing" else "no"])

    a1 = {(r["task"], int(r["replicate"])): r for r in rows if r["arm"] == "contract"}
    a2 = {(r["task"], int(r["replicate"])): r for r in rows if r["arm"] == "contract+repair"}
    tasks = sorted({r["task"] for r in rows})
    with (BATCH / "pairs.csv").open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["task", "replicate", "a1_contract_final", "a2_contract_repair_final",
                    "repair_status", "a1_failure_names", "a2_failure_names",
                    "a1_sha256", "a2_sha256"])
        for t in tasks:
            for rep in sorted(rp for (tt, rp) in a1 if tt == t):
                r1 = a1[(t, rep)]
                r2 = a2.get((t, rep), {})
                w.writerow([t, rep, r1["final"], r2.get("final", ""),
                            r2.get("repair_status", ""), r1["failure_names"],
                            r2.get("failure_names", ""),
                            r1["artifact_sha256"], r2.get("artifact_sha256", "")])
    print("wrote units.tsv, state.tsv, pairs.csv")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
