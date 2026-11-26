#!/usr/bin/env python3
"""Run the sealed audit against a source file and emit one CSV row per test."""
import csv, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TASK = ROOT / "own_case_allocator" / "task"
rows = []
sources, prefix = sys.argv[1:-1], sys.argv[-1]
for src in sources:
    p = Path(src)
    tag = p.parent.name
    exe = Path("/tmp") / f"audit_{tag}_{p.stat().st_mtime_ns}"
    build = subprocess.run(["gcc", "-std=c11", "-O1", "-g", f"-I{TASK}",
                            "audit.c", str(p), "-o", str(exe)],
                           capture_output=True, text=True)
    if build.returncode != 0:
        rows.append({"source": str(p), "test": "BUILD", "status": "BUILD_FAIL",
                     "detail": build.stderr.strip().splitlines()[-1] if build.stderr else ""})
        continue
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    pending = {}
    for line in run.stdout.splitlines():
        if line.startswith("AUDIT_FAIL "):
            rest = line[len("AUDIT_FAIL "):]
            name, _, detail = rest.partition(": ")
            pending[name] = detail
        elif line.startswith("[PASS]"):
            rows.append({"source": str(p), "test": line.split()[1], "status": "PASS", "detail": ""})
        elif line.startswith("[FAIL]"):
            rest = line[len("[FAIL] "):]
            name, _, detail = rest.partition(": ")
            rows.append({"source": str(p), "test": name, "status": "FAIL",
                         "detail": detail or pending.pop(name, "")})
with open(prefix + ".csv", "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=["source", "test", "status", "detail"])
    w.writeheader(); w.writerows(rows)
for r in rows:
    print(f'{Path(r["source"]).parent.name:>14} {r["test"]:<18} {r["status"]:<10} {r["detail"]}')
