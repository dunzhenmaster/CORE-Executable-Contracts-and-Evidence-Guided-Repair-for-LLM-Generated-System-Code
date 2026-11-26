#!/usr/bin/env python3
"""Optional secondary audits (reported separately, never merged into PASS/FAIL).

T1: sealed 18-item audit (experiments/exp_c/audit/audit.c, sha256 checked)
T4: independent stateful model-based tester, 200 scenarios per artifact
"""

from __future__ import annotations

import csv
import hashlib
import json
import subprocess
import sys
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
SLUG = "minimax-m3.1-flash"
OUT = BATCH / "verification" / "secondary_audits"
AUDIT_C = P / "experiments/exp_c/audit/audit.c"
EXPECTED_SHA = "fd53ae5a992ef41032398865dbefd1429d96e3d4c0065da1a9518e4254f98140"


def sha(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def artifacts(task: str, impl: str) -> list[tuple[str, Path]]:
    out = []
    for arm in ("baseline", "contract", "contract+repair"):
        base = BATCH / "units" / SLUG / task / arm
        if not base.is_dir():
            continue
        for rep_dir in sorted(base.iterdir()):
            for attempt in sorted(rep_dir.iterdir()):
                f = attempt / impl
                if f.is_file():
                    out.append((f"{task}/{arm}/{rep_dir.name}", f))
    return out


def t1_audit() -> dict:
    got = sha(AUDIT_C)
    res = {"instrument": str(AUDIT_C), "sha256": got, "sha256_expected": EXPECTED_SHA,
           "sha_match": got == EXPECTED_SHA, "rows": []}
    arts = artifacts("T1", "allocator.c")
    srcs = [str(f) for _, f in arts]
    prefix = str(OUT / "t1_audit")
    cmd = [sys.executable, "run_audit.py", *srcs, prefix]
    p = subprocess.run(cmd, cwd=str(AUDIT_C.parent), capture_output=True, text=True,
                       timeout=1800)
    (OUT / "t1_audit.stdout.txt").write_text(p.stdout + "\n" + p.stderr)
    csv_path = Path(prefix + ".csv")
    if csv_path.is_file():
        rows = list(csv.DictReader(csv_path.open()))
        for r in rows:
            r["unit"] = r["source"]
        res["rows"] = rows
        res["per_unit"] = {}
        for r in rows:
            u = r["source"]
            d = res["per_unit"].setdefault(u, {"PASS": 0, "FAIL": 0, "BUILD_FAIL": 0})
            d[r["status"]] = d.get(r["status"], 0) + 1
    return res


def t4_stateful(seeds: int = 200) -> dict:
    res = {"instrument": "experiments/exp_a/t4_stateful.py", "seeds": seeds, "per_unit": {}}
    for unit, f in artifacts("T4", "kernel.c"):
        so = Path(f"/tmp/sec_audit_{unit.replace('/', '_')}.so")
        b = subprocess.run(["gcc", "-std=c11", "-O1", "-g", "-shared", "-fPIC",
                            "-I", str(P / "own_case_concurrency" / "task"), str(f),
                            "-o", str(so)], capture_output=True, text=True, timeout=180)
        if b.returncode != 0:
            res["per_unit"][unit] = {"status": "BUILD_FAIL", "detail": b.stderr[-300:]}
            continue
        p = subprocess.run([sys.executable, str(P / "experiments/exp_a/t4_stateful.py"),
                            str(so), str(seeds)], capture_output=True, text=True, timeout=3600)
        (OUT / f"t4_stateful_{unit.replace('/', '_')}.jsonl").write_text(p.stdout)
        lines = [ln for ln in p.stdout.splitlines() if ln.strip()]
        summary = lines[-1] if lines else ""
        bad = [ln for ln in lines if '"ok": false' in ln.replace("'", '"')
               or '"ok":false' in ln.replace("'", '"')]
        res["per_unit"][unit] = {"status": "summary", "summary": summary.strip(),
                                 "failing_seeds": len(bad)}
    return res


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    which = sys.argv[1] if len(sys.argv) > 1 else "all"
    out = {}
    if which in ("all", "t1"):
        out["t1_audit"] = t1_audit()
    if which in ("all", "t4"):
        out["t4_stateful"] = t4_stateful()
    path = OUT / f"secondary_audits_{which}.json"
    path.write_text(json.dumps(out, indent=2, ensure_ascii=False) + "\n")
    print(json.dumps({k: (v.get("per_unit") or v.get("rows")) for k, v in out.items()},
                     indent=2, ensure_ascii=False)[:4000])
    print(f"wrote {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
