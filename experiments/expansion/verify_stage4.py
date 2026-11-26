#!/usr/bin/env python3
"""Verify the stage-4 repair arms (T4 5x2, T6 1x2).

Gate: visible, hidden default + seeds 1..20, probes, ASan. Held-out: seeds 21..40.
Audit: T4 -> t4_stateful.py (200 scenarios); T6 -> blind_test (16 checks).
"""
from __future__ import annotations

import csv
import hashlib
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SRC = Path("/tmp/exp_full/stage4_repair")
ARCH = HERE / "stage4_final"
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")
T4 = (ROOT / "own_case_concurrency", "kernel.h", "kernel.c", "t4")
T6 = (ROOT / "own_case_capability", "capability.h", "capability.c", "t6")


def run(cmd, timeout=30):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=ENV)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        return 124, "TIMEOUT"


def fails(text):
    out = []
    for ln in text.splitlines():
        if ln.startswith("[FAIL] "):
            out.append(ln[7:].split(":", 1)[0].strip())
        elif ln.startswith("FAIL "):
            out.append(ln[5:].split(":", 1)[0].strip())
    return out


def one(task, suite, impl, run_id, arm):
    d = SRC / task / f"run{run_id}" / arm
    src = d / impl
    row = {"task": task, "run": run_id, "arm": arm}
    if not src.exists():
        row["error"] = "missing"
        return row
    dest = ARCH / task / f"run{run_id}" / arm
    dest.mkdir(parents=True, exist_ok=True)
    (dest / impl).write_bytes(src.read_bytes())
    row["sha256"] = hashlib.sha256(src.read_bytes()).hexdigest()
    tag = f"{task}_{run_id}_{arm}"

    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "task/test_visible.c"), str(src), "-o", f"/tmp/s4v_{tag}"])
    if rc != 0:
        row["visible"] = "BUILD_FAIL"
    else:
        rc, out = run([f"/tmp/s4v_{tag}"])
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"

    hb = f"/tmp/s4h_{tag}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", hb])
    if rc != 0:
        row.update(hidden="BUILD_FAIL", hidden_fails="", seeds20=0, seeds40=0, hang_seeds="")
    else:
        rc, out = run([hb], timeout=30)
        row["hidden"] = "PASS" if rc == 0 else "FAIL"
        row["hidden_fails"] = ";".join(fails(out))
        c20, c40, hangs = 0, 0, []
        for s in range(1, 41):
            rc, _ = run([hb, str(s)], timeout=10)
            if rc == 0:
                if s <= 20:
                    c20 += 1
                c40 += 1
            elif rc == 124:
                hangs.append(str(s))
        row["seeds20"] = c20
        row["seeds40"] = c40
        row["hang_seeds"] = ",".join(hangs)

    pb = f"/tmp/s4p_{tag}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "harness/probe_edges.c"), str(src), "-o", pb])
    if rc != 0:
        row["probe_fail"] = "BUILD_FAIL"
    else:
        _, out = run([pb])
        row["probe_fail"] = len(fails(out))

    ab = f"/tmp/s4a_{tag}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", ab])
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc, out = run([ab], timeout=60)
        row["asan"] = "clean" if rc == 0 else (
            "sanitizer" if ("AddressSanitizer" in out or "runtime error:" in out) else "hidden_fail")

    # audit
    if task == "t4":
        so = f"/tmp/s4so_{tag}.so"
        rc, _ = run(["gcc", "-std=c11", "-O1", "-fPIC", "-shared", f"-I{suite/'task'}", str(src), "-o", so])
        if rc != 0:
            row["audit"] = "BUILD_FAIL"
        else:
            rc, out = run([sys.executable, str(HERE.parent / "exp_a/t4_stateful.py"), so, "200"], timeout=300)
            bad = sum(1 for ln in out.splitlines()
                      if ln.startswith('{"seed"') and '"violations": []' not in ln)
            row["audit"] = "PASS" if bad == 0 else f"FAIL({bad}/200)"
    else:
        bb = f"/tmp/s4b_{tag}"
        rc, _ = run(["gcc", "-std=c11", "-O2", "-w", f"-I{suite/'task'}",
                     str(HERE.parent / "exp_blind/t6/blind_test.c"), str(src), "-o", bb])
        if rc != 0:
            row["audit"] = "BUILD_FAIL"
        else:
            rc, out = run([bb], timeout=60)
            row["audit"] = "PASS" if rc == 0 else "FAIL(" + ";".join(fails(out)) + ")"

    row["final"] = "PASS" if (row.get("visible") == "PASS" and row.get("hidden") == "PASS"
                              and row.get("seeds20") == 20 and row.get("probe_fail") == 0
                              and row.get("asan") == "clean") else "FAIL"
    return row


def main():
    rows = []
    for n in range(1, 6):
        for arm in ("s1", "s2"):
            rows.append(one("t4", *T4[:1], T4[2], n, arm))
    for arm in ("s1", "s2"):
        rows.append(one("t6", *T6[:1], T6[2], 4, arm))
    fields = ["task", "run", "arm", "sha256", "visible", "hidden", "hidden_fails",
              "seeds20", "seeds40", "hang_seeds", "probe_fail", "asan", "audit", "final", "error"]
    with open(HERE / "results_stage4.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, restval="")
        w.writeheader(); w.writerows(rows)
    print(f"{'task':<5}{'run':<5}{'arm':<5}{'visible':<8}{'hidden':<8}{'s20':<5}{'s40':<5}{'probe':<6}{'asan':<12}{'audit':<16}{'final'}")
    for r in rows:
        print(f"{r['task']:<5}{r['run']:<5}{r['arm']:<5}{str(r.get('visible')):<8}{str(r.get('hidden')):<8}"
              f"{str(r.get('seeds20'))+'/20':<5}{str(r.get('seeds40'))+'/40':<5}{str(r.get('probe_fail')):<6}"
              f"{str(r.get('asan')):<12}{str(r.get('audit')):<16}{r.get('final')}")
        if r.get("hidden_fails"):
            print("    hidden:", r["hidden_fails"][:150])


if __name__ == "__main__":
    main()
