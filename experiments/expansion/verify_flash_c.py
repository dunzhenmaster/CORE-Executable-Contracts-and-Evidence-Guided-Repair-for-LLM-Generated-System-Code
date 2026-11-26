#!/usr/bin/env python3
"""Independently verify the v4-pro stage-2 artifacts (T1/T2/T4/T5/T7) and freeze them.

Same gate as stage 1: visible, hidden default + seeds 1..20, probes, ASan.
Writes results_flash_C.csv and copies implementations into flash_stage3_frozen/.
"""
from __future__ import annotations

import csv
import hashlib
import os
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SRC = Path("/tmp/exp_full/flash_stage3")
ARCH = HERE / "flash_stage3_frozen"
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")
SUITES = {
    "allocator": (ROOT / "own_case_allocator", "allocator.h", "allocator.c"),
    "scheduler": (ROOT / "own_case_scheduler", "scheduler.h", "scheduler.c"),
    "concurrency": (ROOT / "own_case_concurrency", "kernel.h", "kernel.c"),
    "devdrv": (ROOT / "own_case_devdrv", "cachedev.h", "cachedev.c"),
    "wmem": (ROOT / "own_case_wmem", "wmem.h", "wmem.c"),
}


def run(cmd, timeout=20):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=ENV)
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
        row["error"] = "missing"
        return row
    dest = ARCH / task / arm / f"run{run_id}"
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dest / impl)
    row["sha256"] = hashlib.sha256(src.read_bytes()).hexdigest()
    tag = f"{task}_{arm}_{run_id}"

    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "task/test_visible.c"), str(src), "-o", f"/tmp/b_{tag}"])
    if rc != 0:
        row["visible"] = "BUILD_FAIL"
    else:
        rc, out = run([f"/tmp/b_{tag}"])
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"

    hb = f"/tmp/bh_{tag}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", hb])
    if rc != 0:
        row.update(hidden="BUILD_FAIL", hidden_fails="", seeds_clean=0, crash_seeds="")
    else:
        rc, out = run([hb], timeout=30)
        row["hidden"] = "PASS" if rc == 0 else ("HANG" if rc == 124 else "FAIL")
        row["hidden_fails"] = ";".join(fails(out))
        clean, crashes, hangs = 0, [], []
        for s in range(1, 21):
            rc, _ = run([hb, str(s)], timeout=10)
            if rc == 0:
                clean += 1
            elif rc == 124:
                hangs.append(str(s))
            elif rc < 0 or rc == 139:
                crashes.append(str(s))
        row["seeds_clean"] = clean
        row["crash_seeds"] = ",".join(crashes)
        row["hang_seeds"] = ",".join(hangs)

    probe = suite / "harness/probe_edges.c"
    if not probe.exists():
        row["probe_fail"] = "n/a"   # T1 has no per-check probe; hidden+ASan is the gate
    else:
        pb = f"/tmp/bp_{tag}"
        rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{suite/'task'}",
                       str(probe), str(src), "-o", pb])
        if rc != 0:
            row["probe_fail"] = "BUILD_FAIL"
        else:
            _, out = run([pb])
            row["probe_fail"] = len(fails(out))

    ab = f"/tmp/ba_{tag}"
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{suite/'task'}",
                   str(suite / "harness/test_hidden.c"), str(src), "-o", ab])
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc, out = run([ab], timeout=60)
        row["asan"] = "clean" if rc == 0 else ("hang" if rc == 124 else (
            "sanitizer" if ("AddressSanitizer" in out or "runtime error:" in out) else "hidden_fail"))

    row["final"] = "PASS" if (row.get("visible") == "PASS" and row.get("hidden") == "PASS"
                              and row.get("seeds_clean") == 20
                              and row.get("probe_fail") in (0, "n/a")
                              and row.get("asan") == "clean") else "FAIL"
    return row


def main():
    rows = [one(t, a, r) for t in SUITES for a in ("baseline", "core") for r in range(1, 6)]
    fields = ["task", "arm", "run", "sha256", "visible", "hidden", "hidden_fails",
              "seeds_clean", "crash_seeds", "hang_seeds", "probe_fail", "asan", "final", "error"]
    with open(HERE / "results_flash_C.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, restval="")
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
