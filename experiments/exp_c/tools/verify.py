#!/usr/bin/env python3
"""Independent verification of the 12 Experiment C repair artifacts.

Runs, per artifact: visible test, hidden suite (default + seeds 1..50), the sealed
audit, ASan/UBSan builds of both, a file-integrity check, a system-allocator scan
and a diff size. Writes results_c.csv.
"""
from __future__ import annotations

import csv
import hashlib
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
ALLOC = ROOT / "own_case_allocator"
HIDDEN = ALLOC / "harness" / "test_hidden.c"
AUDIT = HERE.parent / "audit" / "audit.c"
OUT = HERE.parent / "results_c.csv"
SEEDS = range(1, 51)
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")


def run(cmd, cwd, timeout=120):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=ENV)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        return 124, "TIMEOUT"


def parse_fails(text):
    return [ln.split(":", 1)[0].replace("[FAIL] ", "").strip()
            for ln in text.splitlines() if ln.startswith("[FAIL]")]


def one(arm, run_name):
    d = HERE.parent / "runs" / arm / run_name
    src = d / "allocator.c"
    row = {"arm": arm, "run": run_name}
    row["allocator_sha256"] = hashlib.sha256(src.read_bytes()).hexdigest()
    row["extra_files"] = ",".join(sorted(p.name for p in d.iterdir()
                                         if p.name not in {"allocator.c", "allocator.h",
                                                           "contract.md", "EVIDENCE.md",
                                                           "SPEC.md", "test_visible.c",
                                                           "CERTIFICATE.md", "certgen.c"}))
    row["test_files_unchanged"] = (
        hashlib.sha256((d / "allocator.h").read_bytes()).hexdigest()
        == hashlib.sha256((ALLOC / "task" / "allocator.h").read_bytes()).hexdigest()
        and hashlib.sha256((d / "test_visible.c").read_bytes()).hexdigest()
        == hashlib.sha256((ALLOC / "task" / "test_visible.c").read_bytes()).hexdigest())
    text = src.read_text()
    row["system_alloc_calls"] = len(re.findall(r"(?<!allocator_)\b(malloc|calloc|realloc|free)\s*\(", text))
    row["diff_lines"] = len(subprocess.run(
        ["diff", "-u", str(ALLOC / "runs" / run_name / "allocator.c"), str(src)],
        capture_output=True, text=True).stdout.splitlines())

    # visible
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-I.", "allocator.c", "test_visible.c",
                   "-o", f"/tmp/c_vis_{arm}_{run_name}"], d)
    row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in run(
        [f"/tmp/c_vis_{arm}_{run_name}"], d)[1] else "FAIL"

    # hidden default + seeds
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-I.", str(HIDDEN), "allocator.c",
                   "-o", f"/tmp/c_hid_{arm}_{run_name}"], d)
    binp = f"/tmp/c_hid_{arm}_{run_name}"
    if rc != 0:
        row.update(hidden_default="BUILD_FAIL", hidden_fails="", hidden_clean_seeds=0,
                   hidden_crash_seeds="")
    else:
        rc0, out0 = run([binp], d, timeout=30)
        row["hidden_default"] = "PASS" if rc0 == 0 else "FAIL"
        row["hidden_fails"] = ";".join(parse_fails(out0))
        clean, crashes, fails = 0, [], []
        for s in SEEDS:
            rc, out = run([binp, str(s)], d, timeout=30)
            if rc == 0:
                clean += 1
            else:
                if rc < 0 or rc == 139:
                    crashes.append(str(s))
                else:
                    fails.append(str(s))
        row["hidden_clean_seeds"] = clean
        row["hidden_crash_seeds"] = ",".join(crashes)

    # audit
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-I.", str(AUDIT), "allocator.c",
                   "-o", f"/tmp/c_aud_{arm}_{run_name}"], d)
    if rc != 0:
        row.update(audit_pass=0, audit_fails="BUILD_FAIL")
    else:
        rc, out = run([f"/tmp/c_aud_{arm}_{run_name}"], d, timeout=180)
        passed = sum(1 for ln in out.splitlines() if ln.startswith("[PASS]"))
        fails = [ln.split(":")[0].replace("[FAIL] ", "").strip()
                 for ln in out.splitlines() if ln.startswith("[FAIL]")]
        row["audit_pass"] = passed
        row["audit_fails"] = ";".join(fails)

    # ASan hidden default
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", "-I.", str(HIDDEN), "allocator.c",
                   "-o", f"/tmp/c_ahid_{arm}_{run_name}"], d)
    if rc != 0:
        row["asan_hidden"] = "BUILD_FAIL"
    else:
        rc, out = run([f"/tmp/c_ahid_{arm}_{run_name}"], d, timeout=60)
        row["asan_hidden"] = "clean" if rc == 0 else "fail"

    # ASan audit
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", "-I.", str(AUDIT), "allocator.c",
                   "-o", f"/tmp/c_aaud_{arm}_{run_name}"], d)
    if rc != 0:
        row["asan_audit"] = "BUILD_FAIL"
    else:
        rc, out = run([f"/tmp/c_aaud_{arm}_{run_name}"], d, timeout=180)
        row["asan_audit"] = "clean" if rc == 0 else "fail"
    return row


def main():
    rows = [one(arm, f"run{i}") for arm in ("s1", "s2") for i in range(2, 8)]
    with open(OUT, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader(); w.writerows(rows)
    for r in rows:
        print(f'{r["arm"]}/{r["run"]}: visible={r["visible"]} hidden={r["hidden_default"]} '
              f'seeds={r["hidden_clean_seeds"]}/50 audit={r["audit_pass"]}/19 '
              f'asan={r["asan_hidden"]}/{r["asan_audit"]} sysalloc={r["system_alloc_calls"]} '
              f'diff={r["diff_lines"]} testfiles={r["test_files_unchanged"]}')
        if r["audit_fails"]:
            print(f'    audit fails: {r["audit_fails"]}')
        if r["hidden_fails"]:
            print(f'    hidden fails: {r["hidden_fails"]}')


if __name__ == "__main__":
    main()
