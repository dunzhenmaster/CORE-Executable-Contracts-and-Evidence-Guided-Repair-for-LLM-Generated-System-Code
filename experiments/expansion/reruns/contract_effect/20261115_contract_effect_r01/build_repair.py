#!/usr/bin/env python3
"""Build A2 repair directories for A1 full-gate failures.

Each repair dir is a copy of the frozen A1 unit plus EVIDENCE.md. The evidence
contains the hidden/probe failure names, the seed list, and the output of a
controller-written reproducer; it never contains hidden-test source.
"""

from __future__ import annotations

import csv
import json
import shutil
import subprocess
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_r01"
UNITS = BATCH / "units" / "doubao"
CERT = BATCH / "repair" / "cert"
REPAIR = BATCH / "repair"

SUITES = {
    "T1": ("own_case_allocator", "allocator.h", "allocator.c"),
    "T3": ("own_case_syscall", "syscall.h", "syscall.c"),
    "T4": ("own_case_concurrency", "kernel.h", "kernel.c"),
    "T6": ("own_case_capability", "capability.h", "capability.c"),
}


def run(cmd: list[str], cwd: Path | None = None, timeout: int = 30) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, cwd=str(cwd) if cwd else None, capture_output=True,
                           text=True, timeout=timeout, errors="replace")
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as exc:
        out = (exc.stdout or "") + (exc.stderr or "")
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        return 124, out + "\nTIMEOUT\n"


def driver(task: str, src: Path) -> str:
    suite, header, impl = SUITES[task]
    inc = PROJECT / suite / "task"
    tag = f"{task}_{src.parent.name}".replace("/", "_")
    if task == "T1":
        code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                         str(CERT / "repro_t1.c"), str(src), "-o", f"/tmp/a2r_{tag}"])
        if code != 0:
            return f"(repro build failed)\n{out}"
        _, out = run([f"/tmp/a2r_{tag}"], timeout=10)
        extra = ""
        code, cg = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                        str(CERT / "certgen_t1.c"), str(src), "-o", f"/tmp/a2c_{tag}"])
        if code == 0:
            _, cgout = run([f"/tmp/a2c_{tag}", "1"], timeout=30)
            tail = "\n".join(cgout.strip().splitlines()[-12:])
            extra = f"\n\nMixed-sequence driver (`certgen` seed 1) tail:\n```\n{tail}\n```\n"
        return out + extra
    if task == "T3":
        code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                         str(CERT / "repro_t3.c"), str(src), "-o", f"/tmp/a2r_{tag}"])
        if code != 0:
            return f"(repro build failed)\n{out}"
        _, out = run([f"/tmp/a2r_{tag}"], timeout=10)
        return out
    if task == "T4":
        code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                         str(CERT / "certgen_t4.c"), str(src), "-o", f"/tmp/a2cg_{tag}"])
        cg = run([f"/tmp/a2cg_{tag}"], timeout=10)[1] if code == 0 else f"(build failed)\n{out}"
        code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                         str(CERT / "repro_t4.c"), str(src), "-o", f"/tmp/a2rp_{tag}"])
        rp = run([f"/tmp/a2rp_{tag}"], timeout=10)[1] if code == 0 else f"(build failed)\n{out}"
        return f"certgen:\n{cg}\nrepro (lock destroy):\n{rp}"
    # T6
    code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", f"-I{inc}",
                     str(CERT / "repro_t6.c"), str(src), "-o", f"/tmp/a2r6_{tag}"])
    if code != 0:
        return f"(repro build failed)\n{out}"
    rc, out = run([f"/tmp/a2r6_{tag}"], timeout=10)
    return f"{out}\n(status {rc})"


def main() -> int:
    fails = list(csv.DictReader((BATCH / "a1_failures.csv").open()))
    results = {(r["task"], r["replicate"]): r
               for r in csv.DictReader((BATCH / "results.csv").open())}
    if (REPAIR / "units.json").exists():
        (REPAIR / "units.json").unlink()
    units = []
    for f in fails:
        task = f["task"]
        rep = f["replicate"]
        suite, header, impl = SUITES[task]
        a1 = UNITS / task / "contract" / f"replicate-{int(rep):02d}" / "attempt-01"
        src = a1 / impl
        if not src.is_file():
            print(f"skip {task}/{rep}: missing A1 artifact")
            continue
        d = REPAIR / "a2" / task / f"replicate-{int(rep):02d}"
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)
        shutil.copytree(a1 / "task", d / "task")
        shutil.copy2(a1 / "contract.md", d / "contract.md")
        shutil.copy2(src, d / impl)
        row = results[(task, rep)]
        hidden = [x.strip() for x in row["hidden_fails"].split(";") if x.strip()]
        probe = [x.strip() for x in row["probe_names"].split(";")
                 if x.strip() and x.strip() != "n/a"]
        seed_fail = row["seed_fails"] or "none"
        repro = driver(task, src)
        evidence = f"""# Structured failure evidence

`{impl}` in this directory passed the visible test but failed the hidden verifier
(full gate). This file is the controller's failure report; it does not contain the
hidden-test source.

## Hidden suite (default seed)

{chr(10).join('- FAIL: ' + h for h in hidden) if hidden else '- (no named hidden failure; see the seed/ASan fields below)'}

Seeds whose full suite run was not clean: {seed_fail}

ASan/UBSan: {row['asan']}

## Per-check probe

{chr(10).join('- FAIL: ' + p for p in probe) if probe else '- (probe clean or n/a; the failures are sequence-level checks that the probe does not replay)'}

## Reproducer (controller-written; not the hidden suite)

```
{repro.strip()}
```

The reproducer prints observed values next to the expected value for each contract
clause. Expected values come from `contract.md`.

## Contract

`contract.md` is authoritative. Reproduce each failure from the contract, then fix
the root cause. Do not special-case the reported inputs, delete or weaken checks,
fake a legal return value, or modify the task files or the contract. Only `{impl}`
may be modified. Keep the visible test printing `VISIBLE TESTS PASSED`.
"""
        (d / "EVIDENCE.md").write_text(evidence, encoding="utf-8")
        units.append({
            "task": task, "replicate": int(rep), "dir": str(d),
            "header": header, "impl": impl,
            "hidden_fails": row["hidden_fails"], "probe_names": row["probe_names"],
            "seed_fails": row["seed_fails"], "asan": row["asan"],
        })
        print(f"built {d}")
    (REPAIR / "units.json").write_text(json.dumps(units, indent=2, ensure_ascii=False))
    print(f"repair units: {len(units)}; wrote {REPAIR/'units.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
