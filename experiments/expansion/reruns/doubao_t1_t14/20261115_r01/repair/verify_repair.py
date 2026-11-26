#!/usr/bin/env python3
"""Verify the doubao repair arms (12 artifacts x S1/S2) and the sealed audits.

Modes:
  --baseline   audit the 12 pre-repair originals and write audit_baseline.csv
  (default)    freeze + verify the 24 repaired artifacts, write results.csv

Gates: visible, hidden default + seeds 1..50 (T1) / 1..40 (T4/T6), probes (T4/T6),
ASan/UBSan, and the three sealed audits (T1 18 checks, T4 200 scenarios,
T6 blind 16 checks). The audits are never copied into a repair workspace.
"""

from __future__ import annotations

import csv
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/doubao_t1_t14/20261115_r01"
REPAIR = BATCH / "repair"
WS = REPAIR / "workspaces"
ARCH = REPAIR / "repaired_units"
LOGS = REPAIR / "verification"

T1 = dict(task="t1", panel="t1_allocator", suite="own_case_allocator",
          header="allocator.h", impl="allocator.c", runs=[1, 2, 3, 4], seeds=50)
T4 = dict(task="t4", panel="t4_concurrency", suite="own_case_concurrency",
          header="kernel.h", impl="kernel.c", runs=[1, 2, 3, 4, 5], seeds=40)
T6 = dict(task="t6", panel="t6_capability", suite="own_case_capability",
          header="capability.h", impl="capability.c", runs=[1, 2, 3], seeds=40)
TASKS = [T1, T4, T6]

AUDIT_T1 = PROJECT / "experiments/exp_c/audit/audit.c"
T4_MODEL = PROJECT / "experiments/exp_a/t4_stateful.py"
AUDIT_T6 = PROJECT / "experiments/exp_blind/t6/blind_test.c"

ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(cmd: list[str], cwd: Path, timeout: int = 120) -> tuple[int, str, str]:
    try:
        p = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True,
                           timeout=timeout, errors="replace", env=ENV)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout or ""
        err = exc.stderr or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        return 124, out, err + f"\nTIMEOUT after {timeout}s\n"


def write_log(stem: Path, out: str, err: str) -> None:
    stem.parent.mkdir(parents=True, exist_ok=True)
    stem.with_suffix(".stdout.txt").write_text(out)
    stem.with_suffix(".stderr.txt").write_text(err)


def hidden_fails(stdout: str) -> list[str]:
    return [ln[7:].strip() for ln in stdout.splitlines() if ln.startswith("[FAIL] ")]


def probe_fails(stdout: str) -> list[str]:
    fails = [ln[5:].strip() for ln in stdout.splitlines() if ln.startswith("FAIL ")]
    fails += [ln[5:].strip() for ln in stdout.splitlines() if ln.startswith("SKIP ")]
    return fails


# ---------------------------------------------------------------- audits


def audit_t1(src: Path, tag: str) -> tuple[str, str, dict[str, str]]:
    exe = f"/tmp/aud_t1_{tag}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-w",
                        f"-I{PROJECT/'own_case_allocator/task'}", str(AUDIT_T1),
                        str(src), "-o", exe], PROJECT)
    if rc != 0:
        return "BUILD_FAIL", err.strip()[-400:], {}
    rc, out, err = run([exe], PROJECT, timeout=180)
    status = "PASS" if "ALL AUDIT TESTS PASSED" in out else ("FAIL" if rc != 124 else "TIMEOUT")
    fails = [ln.split("]", 1)[1].split(":", 1)[0].strip()
             for ln in out.splitlines() if ln.startswith("[FAIL]")]
    per = {}
    for ln in out.splitlines():
        if ln.startswith("[PASS] "):
            per[ln.split()[1]] = "PASS"
        elif ln.startswith("[FAIL] "):
            per[ln.split("]", 1)[1].strip().split(":", 1)[0].strip()] = "FAIL"
    detail = "; ".join(fails)
    return status, detail, per


def audit_t4(src: Path, tag: str) -> tuple[str, str, dict[str, str]]:
    so = f"/tmp/aud_t4_{tag}.so"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-fPIC", "-shared", "-w",
                        f"-I{PROJECT/'own_case_concurrency/task'}", str(src), "-o", so], PROJECT)
    if rc != 0:
        return "BUILD_FAIL", err.strip()[-400:], {}
    rc, out, err = run([sys.executable, str(T4_MODEL), so, "200"], PROJECT, timeout=600)
    summary = None
    for line in out.splitlines():
        if '"summary"' in line:
            try:
                summary = json.loads(line)
            except json.JSONDecodeError:
                pass
    if summary is None:
        # RecursionError / crash / timeout in the instrument itself.
        return "ERROR", (err.strip().splitlines()[-1] if err.strip() else "no summary")[:400], {}
    failing = summary["summary"]["failing_seeds"]
    status = "PASS" if failing == 0 else f"FAIL({failing}/200)"
    detail = ""
    if failing:
        for line in out.splitlines():
            if line.startswith('{"seed"') and '"violations": []' not in line:
                try:
                    detail = "; ".join(json.loads(line)["violations"][:4])
                except (json.JSONDecodeError, KeyError):
                    pass
                break
    return status, detail, {"failing_seeds": str(failing)}


def audit_t6(src: Path, tag: str) -> tuple[str, str, dict[str, str]]:
    exe = f"/tmp/aud_t6_{tag}"
    rc, out, err = run(["gcc", "-std=c11", "-O2", "-w",
                        f"-I{PROJECT/'own_case_capability/task'}", str(AUDIT_T6),
                        str(src), "-o", exe], PROJECT)
    if rc != 0:
        return "BUILD_FAIL", err.strip()[-400:], {}
    rc, out, err = run([exe], PROJECT, timeout=120)
    per = {}
    for ln in out.splitlines():
        if ln.startswith("PASS "):
            per[ln[5:].strip()] = "PASS"
        elif ln.startswith("FAIL "):
            per[ln[5:].split(":", 1)[0].strip()] = "FAIL"
    if "ALL BLIND TESTS PASSED" in out and rc == 0:
        return "PASS", "", per
    if rc < 0 or rc == 139:
        return "FAIL(crash)", "SIGSEGV before completion", per
    fails = [k for k, v in per.items() if v == "FAIL"]
    return ("FAIL" if fails else "ERROR"), "; ".join(fails)[:400], per


AUDITS = {"t1": audit_t1, "t4": audit_t4, "t6": audit_t6}


# ---------------------------------------------------------------- baseline


def baseline() -> int:
    rows = []
    for spec in TASKS:
        for run_id in spec["runs"]:
            src = BATCH / "units" / spec["panel"] / f"replicate-{run_id:02d}" / spec["impl"]
            status, detail, per = AUDITS[spec["task"]](src, f"{spec['task']}{run_id}")
            rows.append({"task": spec["task"], "run": run_id, "status": status,
                         "detail": detail, "checks": json.dumps(per, sort_keys=True)})
            print(f"{spec['task']} run{run_id}: {status} {detail[:160]}")
    with (REPAIR / "audit_baseline.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["task", "run", "status", "detail", "checks"])
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {REPAIR/'audit_baseline.csv'}")
    return 0


# ---------------------------------------------------------------- repaired


def seed_scan(harness: Path, src: Path, n: int, timeout: int = 60) -> tuple[int, str]:
    for seed in range(1, n + 1):
        rc, out, _ = run([str(harness / "run_hidden.sh"), str(src), str(seed)], harness,
                         timeout=timeout)
        if rc != 0 or "ALL HIDDEN TESTS PASSED" not in out:
            return seed - 1, f"seed {seed}" + (" (timeout)" if rc == 124 else "")
    return n, ""


def verify_unit(spec: dict, run_id: int, arm: str) -> dict:
    src = WS / spec["task"] / f"run{run_id}" / arm / spec["impl"]
    tag = f"{spec['task']}{run_id}{arm}"
    row = {"task": spec["task"], "run": run_id, "arm": arm, "sha256": "",
           "visible": "", "hidden": "", "hidden_fails": "", "seeds": "",
           "seed_fail": "", "probe_fail": "", "asan": "", "audit": "",
           "audit_detail": "", "task_files": "", "impl_changed": "",
           "final": "", "note": ""}
    if not src.is_file():
        row.update(visible="MISSING", final="FAIL", note="no implementation produced")
        return row

    d = ARCH / spec["task"] / f"run{run_id}" / arm
    d.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, d / spec["impl"])
    row["sha256"] = sha256(d / spec["impl"])
    logs = LOGS / spec["task"] / f"run{run_id}" / arm
    suite = PROJECT / spec["suite"]
    harness = suite / "harness"
    ws = WS / spec["task"] / f"run{run_id}" / arm
    changed = []
    for name in ("SPEC.md", spec["header"], "test_visible.c"):
        if sha256(ws / "task" / name) != sha256(suite / "task" / name):
            changed.append(name)
    row["task_files"] = "ok" if not changed else "MODIFIED:" + ",".join(changed)
    orig = BATCH / "units" / spec["panel"] / f"replicate-{run_id:02d}" / spec["impl"]
    row["impl_changed"] = "yes" if sha256(src) != sha256(orig) else "no"

    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                        "task/test_visible.c", spec["impl"], "-o", "visible"],
                       WS / spec["task"] / f"run{run_id}" / arm)
    if rc == 0:
        rc, out, err = run(["./visible"], WS / spec["task"] / f"run{run_id}" / arm)
    (WS / spec["task"] / f"run{run_id}" / arm / "visible").unlink(missing_ok=True)
    row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"
    write_log(logs / "visible", out, err)

    rc, out, err = run([str(harness / "run_hidden.sh"), str(src)], harness, timeout=300)
    row["hidden"] = "PASS" if rc == 0 and "ALL HIDDEN TESTS PASSED" in out else "FAIL"
    row["hidden_fails"] = "; ".join(hidden_fails(out))
    write_log(logs / "hidden", out, err)

    passed, fail = seed_scan(harness, src, spec["seeds"])
    row["seeds"] = f"{passed}/{spec['seeds']}"
    row["seed_fail"] = fail
    write_log(logs / "seeds", f"passed={passed}/{spec['seeds']} first_fail={fail}\n", "")

    if spec["task"] == "t1":
        row["probe_fail"] = "n/a"
    else:
        pb = f"/tmp/probe_rep_{tag}"
        rc, out, err = run(["gcc", "-std=c11", "-Wall", "-Wextra", "-O1", "-g",
                            "-I../task", "probe_edges.c", str(src), "-o", pb],
                           harness, timeout=120)
        if rc != 0:
            row["probe_fail"] = "BUILD_FAIL"
        else:
            rc, out, err = run([pb], harness, timeout=120)
            fails = probe_fails(out)
            row["probe_fail"] = str(len(fails)) if rc == 0 or fails else "CRASH"
        write_log(logs / "probe", out, err)

    rc, out, err = run([str(harness / "run_asan.sh"), str(src)], harness, timeout=300)
    dirty = ("AddressSanitizer" in err or "runtime error:" in err
             or "UndefinedBehaviorSanitizer" in err)
    ran = ("[PASS]" in out or "ALL HIDDEN TESTS PASSED" in out
           or "HIDDEN TEST(S) FAILED" in out)
    row["asan"] = ("sanitizer" if dirty else "timeout" if rc == 124
                   else "clean" if ran else "BUILD_FAIL")
    write_log(logs / "asan", out, err)

    status, detail, per = AUDITS[spec["task"]](src, tag)
    row["audit"] = status
    row["audit_detail"] = detail
    (logs / "audit.json").write_text(json.dumps(per, indent=2, sort_keys=True))

    final = (row["task_files"] == "ok"
             and row["visible"] == "PASS" and row["hidden"] == "PASS"
             and row["seeds"] == f"{spec['seeds']}/{spec['seeds']}"
             and row["probe_fail"] in ("n/a", "0")
             and row["asan"] == "clean"
             and status == "PASS")
    row["final"] = "PASS" if final else "FAIL"
    return row


def verify() -> int:
    rows = []
    for spec in TASKS:
        for run_id in spec["runs"]:
            for arm in ("s1", "s2"):
                row = verify_unit(spec, run_id, arm)
                rows.append(row)
                print(f"{spec['task']} run{run_id} {arm}: {row['final']} "
                      f"(visible={row['visible']}, hidden={row['hidden']}, "
                      f"seeds={row['seeds']}, probe={row['probe_fail']}, "
                      f"asan={row['asan']}, audit={row['audit']})", flush=True)
    fields = list(rows[0].keys())
    with (REPAIR / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields)
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {REPAIR/'results.csv'}")
    return 0


if __name__ == "__main__":
    sys.exit(baseline() if "--baseline" in sys.argv else verify())
