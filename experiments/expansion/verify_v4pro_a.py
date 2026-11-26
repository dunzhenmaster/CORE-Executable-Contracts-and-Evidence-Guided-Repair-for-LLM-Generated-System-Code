#!/usr/bin/env python3
"""Independently verify the v4-pro batch A artifacts and freeze them.

For each (task, arm, run): visible, hidden default + seeds 1..20, probes, ASan.
Copies the implementation into experiments/expansion/v4pro/ and writes
results_v4pro_A.csv.
"""
from __future__ import annotations

import csv
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SRC = Path("/tmp/exp_full/v4pro")
ARCH = HERE / "v4pro"
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")
SUITES = {
    "syscall": (ROOT / "own_case_syscall", "syscall.h", "syscall.c"),
    "capability": (ROOT / "own_case_capability", "capability.h", "capability.c"),
}


def run(cmd, cwd=None, timeout=180):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                           timeout=timeout, env=ENV)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        return 124, "TIMEOUT"


def fails(text):
    return [ln.split(":", 1)[0].replace("[FAIL] ", "").strip()
            for ln in text.splitlines() if ln.startswith("[FAIL]")]


def one(task, arm, run_id):
    suite, hdr, impl = SUITES[task]
    d = SRC / task / arm / f"run{run_id}"
    src = d / impl
    row = {"task": task, "arm": arm, "run": run_id}
    if not src.exists():
        row.update(error="missing")
        return row
    dest = ARCH / task / arm / f"run{run_id}"
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest / impl)
    row["sha256"] = hashlib.sha256(src.read_bytes()).hexdigest()

    # visible
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "task/test_visible.c"), str(src), "-o", f"/tmp/e2v_{task}_{arm}_{run_id}"])
    if rc != 0:
        row["visible"] = "BUILD_FAIL"
    else:
        rc, out = run([f"/tmp/e2v_{task}_{arm}_{run_id}"])
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"

    # hidden default + seeds
    hb = f"/tmp/e2h_{task}_{arm}_{run_id}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", hb])
    if rc != 0:
        row.update(hidden="BUILD_FAIL", hidden_fails="", seeds_clean=0, crash_seeds="")
    else:
        rc, out = run([hb])
        row["hidden"] = "PASS" if rc == 0 else "FAIL"
        row["hidden_fails"] = ";".join(fails(out))
        clean, crashes = 0, []
        for s in range(1, 21):
            rc, _ = run([hb, str(s)])
            if rc == 0:
                clean += 1
            elif rc < 0 or rc == 139:
                crashes.append(str(s))
        row["seeds_clean"] = clean
        row["crash_seeds"] = ",".join(crashes)

    # probes
    pb = f"/tmp/e2p_{task}_{arm}_{run_id}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "harness/probe_edges.c"), str(src), "-o", pb])
    if rc != 0:
        row["probe_fail"] = "BUILD_FAIL"
    else:
        _, out = run([pb])
        row["probe_fail"] = len(fails(out))

    # ASan hidden
    ab = f"/tmp/e2a_{task}_{arm}_{run_id}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", ab])
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc, out = run([ab])
        if rc == 0:
            row["asan"] = "clean"
        elif "AddressSanitizer" in out or "runtime error:" in out:
            row["asan"] = "sanitizer"
        else:
            row["asan"] = "hidden_fail"

    row["final"] = "PASS" if (row.get("visible") == "PASS" and row.get("hidden") == "PASS"
                              and row.get("seeds_clean") == 20 and row.get("probe_fail") == 0
                              and row.get("asan") == "clean") else "FAIL"
    return row


def main():
    rows = [one(t, a, r) for t in ("syscall", "capability")
            for a in ("baseline", "core") for r in range(1, 6)]
    with open(HERE / "results_v4pro_A.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader(); w.writerows(rows)
    print(f"{'task':<12}{'arm':<10}{'visible':<8}{'hidden':<8}{'seeds':<7}{'probe':<7}{'asan':<12}{'final'}")
    for r in rows:
        print(f"{r['task']:<12}{r['arm']:<10}{str(r.get('visible')):<8}{str(r.get('hidden')):<8}"
              f"{str(r.get('seeds_clean'))+'/20':<7}{str(r.get('probe_fail')):<7}"
              f"{str(r.get('asan')):<12}{r.get('final')}")
        if r.get("hidden_fails"):
            print("    ", r["hidden_fails"][:160])


if __name__ == "__main__":
    main()
