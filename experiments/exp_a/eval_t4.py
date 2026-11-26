#!/usr/bin/env python3
"""Evaluate the five T4 full-contract round-0 artifacts with two detectors.

CORE gate: hidden suite default + seeds 1..20, probes (41 checks), ASan/UBSan.
Ordinary detector: experiments/exp_a/t4_stateful.py, 200 randomized scenarios.

Writes t4_cell.csv and prints a paired table.
"""
from __future__ import annotations

import csv
import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
K = ROOT / "own_case_concurrency"
TASK = K / "task"
HIDDEN = K / "harness" / "test_hidden.c"
PROBE = K / "harness" / "probe_edges.c"
ORD = HERE / "t4_stateful.py"
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")


def run(cmd, cwd=None, timeout=180):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                           timeout=timeout, env=ENV)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        return 124, "TIMEOUT"


def fails(text):
    out = []
    for ln in text.splitlines():
        if ln.startswith("[FAIL]"):
            out.append(ln.split(":", 1)[0].replace("[FAIL] ", "").strip())
        elif ln.startswith("FAIL "):
            out.append(ln[5:].strip())
    return out


def one(run_name):
    d = HERE / "t4_round0" / run_name
    src = d / "kernel.c"
    row = {"run": run_name, "sha256": __import__("hashlib").sha256(src.read_bytes()).hexdigest()}

    hid = f"/tmp/t4h_{run_name}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{TASK}", str(HIDDEN), str(src), "-o", hid])
    if rc != 0:
        row.update(hidden="BUILD_FAIL", hidden_fails="", seeds_clean=0, crash_seeds="")
    else:
        rc0, out0 = run([hid], timeout=120)
        row["hidden"] = "PASS" if rc0 == 0 else "FAIL"
        row["hidden_fails"] = ";".join(fails(out0))
        clean, crashes = 0, []
        for s in range(1, 21):
            rc, _ = run([hid, str(s)], timeout=120)
            if rc == 0:
                clean += 1
            elif rc < 0 or rc == 139:
                crashes.append(str(s))
        row["seeds_clean"] = clean
        row["crash_seeds"] = ",".join(crashes)

    pr = f"/tmp/t4p_{run_name}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{TASK}", str(PROBE), str(src), "-o", pr])
    if rc != 0:
        row["probe_fail"] = "BUILD_FAIL"
    else:
        _, out = run([pr], timeout=120)
        row["probe_fail"] = len(fails(out))

    a = f"/tmp/t4a_{run_name}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{TASK}", str(HIDDEN), str(src), "-o", a])
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc, out = run([a], timeout=120)
        if rc == 0:
            row["asan"] = "clean"
        elif "AddressSanitizer" in out or "runtime error:" in out:
            row["asan"] = "sanitizer"
        else:
            row["asan"] = "hidden_fail"

    so = f"/tmp/t4so_{run_name}.so"
    rc, out = run(["gcc", "-std=c11", "-O1", "-fPIC", "-shared", f"-I{TASK}", str(src), "-o", so])
    if rc != 0:
        row.update(ord_fail_seeds="BUILD_FAIL", ord_violations="")
    else:
        rc, out = run([sys.executable, str(ORD), so, "200"], timeout=300)
        bad, msgs = 0, []
        for ln in out.splitlines():
            if ln.startswith('{"seed"'):
                rec = json.loads(ln)
                if rec["violations"]:
                    bad += 1
                    if len(msgs) < 4:
                        msgs.extend(rec["violations"][:1])
        row["ord_fail_seeds"] = bad
        row["ord_violations"] = ";".join(msgs[:4])

    row["core_verdict"] = "PASS" if (row.get("hidden") == "PASS" and row.get("seeds_clean") == 20
                                     and row.get("probe_fail") == 0 and row.get("asan") == "clean") else "FAIL"
    row["ord_verdict"] = "PASS" if row.get("ord_fail_seeds") == 0 else "FAIL"
    return row


def main():
    rows = [one(f"run{i}") for i in range(1, 6)]
    out = HERE / "t4_cell.csv"
    with open(out, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader(); w.writerows(rows)
    print(f"{'run':<6}{'CORE':<6}{'hidden':<8}{'seeds':<7}{'probe':<6}{'asan':<7}{'ordinary':<9}{'ord_fail':<9}")
    for r in rows:
        print(f"{r['run']:<6}{r['core_verdict']:<6}{r['hidden']:<8}{str(r['seeds_clean'])+'/20':<7}"
              f"{str(r['probe_fail']):<6}{str(r['asan']):<7}{r['ord_verdict']:<9}{r['ord_fail_seeds']}")
        if r["ord_violations"]:
            print("    ", r["ord_violations"][:220])


if __name__ == "__main__":
    main()
