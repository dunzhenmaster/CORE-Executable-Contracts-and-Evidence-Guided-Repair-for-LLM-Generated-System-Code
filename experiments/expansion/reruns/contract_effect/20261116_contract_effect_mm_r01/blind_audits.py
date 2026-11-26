#!/usr/bin/env python3
"""Secondary audit: blind-written contract-driven testers (T4, T6).

The testers in experiments/exp_blind were written from contract.md + header +
SPEC.md only, without seeing the hidden suite or any artifact. They are
reported separately and never merged into the PASS/FAIL verdict.
"""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
SLUG = "minimax-m3.1-flash"
OUT = BATCH / "verification" / "secondary_audits"
CFG = {
    "T4": {"impl": "kernel.c", "tester": P / "experiments/exp_blind/t4/blind_test.c",
           "inc": P / "own_case_concurrency/task", "seeds": 5},
    "T6": {"impl": "capability.c", "tester": P / "experiments/exp_blind/t6/blind_test.c",
           "inc": P / "own_case_capability/task", "seeds": 5},
}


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


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    res = {}
    for task, cfg in CFG.items():
        per = {}
        for unit, f in artifacts(task, cfg["impl"]):
            binp = Path(f"/tmp/blind_{task}_{unit.replace('/', '_')}")
            b = subprocess.run(["gcc", "-std=c11", "-O2", "-w", "-I", str(cfg["inc"]),
                                str(cfg["tester"]), str(f), "-o", str(binp)],
                               capture_output=True, text=True, timeout=300)
            if b.returncode != 0:
                per[unit] = {"status": "BUILD_FAIL", "detail": b.stderr[-300:]}
                continue
            seeds = []
            fails = set()
            hangs = 0
            for s in range(1, cfg["seeds"] + 1):
                try:
                    p = subprocess.run([str(binp), str(s)], capture_output=True, text=True,
                                       timeout=60)
                except subprocess.TimeoutExpired:
                    hangs += 1
                    seeds.append({"seed": s, "rc": "TIMEOUT"})
                    fails.add(f"hang_seed_{s}")
                    continue
                seeds.append({"seed": s, "rc": p.returncode})
                for ln in p.stdout.splitlines():
                    if ln.startswith("FAIL "):
                        fails.add(ln[5:].split(":")[0].strip())
            per[unit] = {"status": "ok", "seed_rcs": [x["rc"] for x in seeds],
                         "failing_checks": sorted(fails), "hangs": hangs}
            binp.unlink(missing_ok=True)
            print(f"  {unit}: {per[unit]}", flush=True)
        res[task] = {"tester": str(cfg["tester"]), "seeds": cfg["seeds"], "per_unit": per}
    (OUT / "blind_audits.json").write_text(json.dumps(res, indent=2, ensure_ascii=False) + "\n")
    for task, r in res.items():
        print(f"== {task}")
        for unit, d in r["per_unit"].items():
            print(f"  {unit}: rc={d.get('seed_rcs')} failing={d.get('failing_checks')} "
                  f"{d.get('status','')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
