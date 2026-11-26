#!/usr/bin/env python3
"""Independent gate runner for the 2026-11-16 contract-effect batch (MiniMax-M3.1-Flash).

Gates per unit:
  visible : gcc + run, exit 0 and "VISIBLE TESTS PASSED"
  hidden  : gcc + run, exit 0 and "ALL HIDDEN TESTS PASSED" (default seed)
  seeds   : same binary with argv seed 1..20, every run must pass
  probe   : gcc + run probe_edges.c, exit 0, no FAIL/SKIP lines (T1 n/a)
  asan    : gcc with -fsanitize=address,undefined + run; a sanitizer
            diagnostic in the text is a failure, exit code alone is not

Modes:
  --refcheck            verify each suite's reference implementation (must PASS)
  (default)             verify generation artifacts, freeze to units/
  --repair              verify repaired artifacts, freeze to units/.../contract+repair
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
MODEL = "MiniMax-M3.1-Flash"
LEVEL = "none"
SLUG = "minimax-m3.1-flash"
GEN = Path("/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash")

TASKS = {
    "T1": {"suite": "own_case_allocator", "hdr": "allocator.h", "impl": "allocator.c",
           "contract": PROJECT/"experiments/expansion/contracts/allocator.md"},
    "T3": {"suite": "own_case_syscall", "hdr": "syscall.h", "impl": "syscall.c",
           "contract": PROJECT/"rq6/contracts/syscall.md"},
    "T4": {"suite": "own_case_concurrency", "hdr": "kernel.h", "impl": "kernel.c",
           "contract": PROJECT/"rq6/contracts/kernel.md"},
    "T6": {"suite": "own_case_capability", "hdr": "capability.h", "impl": "capability.c",
           "contract": PROJECT/"rq6/contracts/capability.md"},
}
ARMS = ["baseline", "contract"]
SEED_REPS = range(1, 21)
# unit -> attempt directory holding the frozen artifact.  T4/baseline/01 was
# re-dispatched once after an infrastructure failure (DEVIATIONS D6), so its
# artifact is the attempt-02 one.
ATTEMPTS = {("T4", "baseline", 1): "attempt-02"}
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd: list[str], cwd: Path | None = None, timeout: int = 180) -> tuple[int, str, str]:
    try:
        p = subprocess.run(cmd, cwd=str(cwd) if cwd else None, capture_output=True,
                           text=True, timeout=timeout, errors="replace", env=ENV)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout or ""
        err = exc.stderr or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        return 124, out, err + f"\nTIMEOUT after {timeout}s\n"


def fails(text: str) -> list[str]:
    return [ln[len("[FAIL]"):].strip() for ln in text.splitlines()
            if ln.startswith("[FAIL]")]


def probe_fails(text: str) -> list[str]:
    out = []
    for ln in text.splitlines():
        if ln.startswith("FAIL "):
            out.append(ln[len("FAIL "):].strip())
        elif ln.startswith("SKIP "):
            out.append("SKIP " + ln[len("SKIP "):].strip())
    return out


def write_logs(logdir: Path, stem: str, code: int, out: str, err: str) -> None:
    logdir.mkdir(parents=True, exist_ok=True)
    (logdir / f"{stem}.stdout.txt").write_text(out)
    (logdir / f"{stem}.stderr.txt").write_text(err)
    (logdir / f"{stem}.exit.txt").write_text(str(code) + "\n")


def gate_unit(task_id: str, arm: str, rep: int, src: Path, logdir: Path,
              attempt: str) -> dict:
    t = TASKS[task_id]
    suite = PROJECT / t["suite"]
    hdr, impl = t["hdr"], t["impl"]
    tag = f"{task_id}_{arm}_{rep}"
    row = {
        "model": MODEL, "reasoning_variant": LEVEL, "task": task_id, "arm": arm,
        "replicate": rep, "attempt": attempt,
        "source_path": str(src), "artifact_path": "", "artifact_sha256": "",
        "artifact_bytes": "", "artifact_stable": "",
        "visible": "", "visible_last": "", "hidden": "", "hidden_fails": "",
        "seeds_clean": "", "seed_fails": "", "probe": "", "probe_fails": "",
        "asan": "", "asan_note": "", "final": "", "failure_names": "", "note": "",
    }
    if not src.is_file():
        row["final"] = "missing"
        row["note"] = f"no artifact at {src}"
        return row

    row["artifact_sha256"] = sha256(src)
    row["artifact_bytes"] = str(src.stat().st_size)

    with open(src, "r", errors="replace") as f:
        first = f.read(1)
    if not first:
        row["final"] = "missing"
        row["note"] = "empty artifact"
        return row

    # visible
    vis_bin = f"/tmp/ce_v_{tag}_{attempt}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", str(suite/"task"),
                        str(suite/"task/test_visible.c"), str(src), "-o", vis_bin])
    write_logs(logdir, "visible-build", rc, out, err)
    if rc != 0:
        row["visible"] = "BUILD_FAIL"
        row["visible_last"] = (err.strip().splitlines() or [""])[-1]
    else:
        rc, out, err = run([vis_bin], timeout=120)
        write_logs(logdir, "visible-run", rc, out, err)
        lines = out.strip().splitlines()
        row["visible_last"] = lines[-1] if lines else ""
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else "FAIL"
        Path(vis_bin).unlink(missing_ok=True)

    # hidden default
    hid_bin = f"/tmp/ce_h_{tag}_{attempt}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", str(suite/"task"),
                        str(suite/"harness/test_hidden.c"), str(src), "-o", hid_bin])
    write_logs(logdir, "hidden-build", rc, out, err)
    seed_fail_list: list[str] = []
    seeds_clean = 0
    if rc != 0:
        row["hidden"] = "BUILD_FAIL"
        row["seeds_clean"] = "0"
        row["seed_fails"] = "build-fail"
    else:
        rc, out, err = run([hid_bin], timeout=120)
        write_logs(logdir, "hidden-default", rc, out, err)
        if rc == 124:
            row["hidden"] = "HANG"
        elif rc == 0 and "ALL HIDDEN TESTS PASSED" in out:
            row["hidden"] = "PASS"
        else:
            row["hidden"] = "FAIL"
        row["hidden_fails"] = "; ".join(fails(out))
        if row["hidden"] == "HANG":
            row["seeds_clean"] = "0"
            row["seed_fails"] = "skipped: default hidden hangs"
            seed_fail_list = ["default-hang"]
        else:
            for s in SEED_REPS:
                rc, out, err = run([hid_bin, str(s)], timeout=60)
                write_logs(logdir, f"hidden-seed-{s:02d}", rc, out, err)
                if rc == 0 and "ALL HIDDEN TESTS PASSED" in out:
                    seeds_clean += 1
                else:
                    why = "timeout" if rc == 124 else "fail"
                    fs = fails(out)
                    seed_fail_list.append(f"seed {s} ({why})" +
                                          (" " + "; ".join(fs) if fs else ""))
            row["seeds_clean"] = str(seeds_clean)
            row["seed_fails"] = "; ".join(seed_fail_list)
        Path(hid_bin).unlink(missing_ok=True)

    # probe
    probe_src = suite / "harness/probe_edges.c"
    if not probe_src.is_file():
        row["probe"] = "n/a"
    else:
        pb = f"/tmp/ce_p_{tag}_{attempt}"
        rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", str(suite/"task"),
                            str(probe_src), str(src), "-o", pb])
        write_logs(logdir, "probe-build", rc, out, err)
        if rc != 0:
            row["probe"] = "BUILD_FAIL"
        else:
            rc, out, err = run([pb], timeout=120)
            write_logs(logdir, "probe-run", rc, out, err)
            pf = probe_fails(out)
            row["probe_fails"] = "; ".join(pf)
            row["probe"] = "PASS" if rc == 0 and not pf else ("CRASH" if rc != 0 else "FAIL")
            Path(pb).unlink(missing_ok=True)

    # ASan/UBSan: diagnostics decide, not the exit code
    ab = f"/tmp/ce_a_{tag}_{attempt}"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", str(suite/"task"),
                        str(suite/"harness/test_hidden.c"), str(src), "-o", ab])
    write_logs(logdir, "asan-build", rc, out, err)
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
        row["asan_note"] = "sanitizer build failed"
    else:
        rc, out, err = run([ab], timeout=120)
        write_logs(logdir, "asan-run", rc, out, err)
        text = out + err
        dirty = ("AddressSanitizer" in text or "runtime error:" in text
                 or "UndefinedBehaviorSanitizer" in text)
        if rc == 124:
            row["asan"] = "hang"
            row["asan_note"] = "timeout"
        elif dirty:
            row["asan"] = "sanitizer"
            row["asan_note"] = "sanitizer diagnostic"
        elif rc == 0:
            row["asan"] = "clean"
            row["asan_note"] = "clean"
        else:
            row["asan"] = "hidden_fail"
            row["asan_note"] = "hidden assertion failed; no sanitizer diagnostic"
        Path(ab).unlink(missing_ok=True)

    names = []
    for line in row["hidden_fails"].split(";"):
        name = line.strip().split(":")[0].strip()
        if name:
            names.append(name)
    for line in row["probe_fails"].split(";"):
        name = line.strip()
        if name:
            names.append(name)
    row["failure_names"] = "; ".join(dict.fromkeys(names))

    row["final"] = "PASS" if (
        row["visible"] == "PASS" and row["hidden"] == "PASS"
        and row["seeds_clean"] == "20" and row["probe"] in ("PASS", "n/a")
        and row["asan"] == "clean"
    ) else "FAIL"
    row["artifact_stable"] = "yes" if sha256(src) == row["artifact_sha256"] else "changed"
    return row


def freeze_unit(task_id: str, arm: str, rep: int, src: Path, attempt: str,
                dest_arm: str | None = None) -> Path:
    t = TASKS[task_id]
    suite = PROJECT / t["suite"]
    arm_name = dest_arm or arm
    dest = BATCH/"units"/SLUG/task_id/arm_name/f"replicate-{rep:02d}"/attempt
    dest.mkdir(parents=True, exist_ok=True)
    (dest/"task").mkdir(exist_ok=True)
    for name in ("SPEC.md", t["hdr"], "test_visible.c"):
        shutil.copy2(suite/"task"/name, dest/"task"/name)
    shutil.copy2(src, dest/t["impl"])
    if arm_name in ("contract", "contract+repair"):
        shutil.copy2(t["contract"], dest/"contract.md")
    return dest


def verify_one(task_id: str, arm: str, rep: int, src: Path, logdir: Path,
               attempt: str, dest_arm: str | None = None) -> dict:
    dest = freeze_unit(task_id, arm, rep, src, attempt, dest_arm)
    frozen = dest/TASKS[task_id]["impl"]
    row = gate_unit(task_id, arm, rep, frozen, logdir, attempt)
    row["artifact_path"] = str(frozen)
    if row["artifact_stable"] != "yes" and row["final"] != "missing":
        # artifact changed after freeze: re-freeze and re-verify once
        dest2 = dest.parent/"attempt-02-retry"
        dest2.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest2/TASKS[task_id]["impl"])
        row2 = gate_unit(task_id, arm, rep, dest2/TASKS[task_id]["impl"],
                         logdir.parent/f"{logdir.name}-retry", attempt + "-retry")
        row2["artifact_path"] = str(dest2/TASKS[task_id]["impl"])
        row2["note"] = "artifact changed after first freeze; re-frozen and re-verified"
        return row2
    return row


def refcheck() -> int:
    refs = {
        "T1": PROJECT/"own_case_allocator/runs/run1/allocator.c",
        "T3": PROJECT/"own_case_syscall/reference/syscall.c",
        "T4": PROJECT/"own_case_concurrency/reference/kernel.c",
        "T6": PROJECT/"own_case_capability/reference/capability.c",
    }
    bad = 0
    rows = []
    for tid, src in refs.items():
        logdir = BATCH/"verification"/"refcheck"/tid
        row = gate_unit(tid, "reference", 1, src, logdir, "ref")
        rows.append(row)
        ok = row["final"] == "PASS"
        bad += 0 if ok else 1
        print(f"{tid}: {row['final']} visible={row['visible']} hidden={row['hidden']} "
              f"seeds={row['seeds_clean']}/20 probe={row['probe']} asan={row['asan']} "
              f"{row['failure_names']} :: {row['hidden_fails'][:120]}", flush=True)
    with (BATCH/"results_refcheck.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader(); w.writerows(rows)
    print("REFCHECK:", "PASS" if bad == 0 else f"{bad} FAILURE(S)")
    return 0 if bad == 0 else 1


def generation(only: list[str] | None, reps: list[int] | None) -> int:
    rows = []
    for tid in TASKS:
        if only and tid not in only:
            continue
        for arm in ARMS:
            for rep in (reps or range(1, 6)):
                src = GEN/tid/arm/f"run{rep}"/TASKS[tid]["impl"]
                attempt = ATTEMPTS.get((tid, arm, rep), "attempt-01")
                logdir = (BATCH/"verification"/SLUG/tid/arm/f"replicate-{rep:02d}"
                          /attempt)
                row = verify_one(tid, arm, rep, src, logdir, attempt)
                rows.append(row)
                print(f"{tid}/{arm}/run{rep}: {row['final']} "
                      f"(visible={row['visible']}, hidden={row['hidden']}, "
                      f"seeds={row['seeds_clean']}/20, probe={row['probe']}, "
                      f"asan={row['asan']}) {row['failure_names'][:120]}", flush=True)
    if rows:
        out = BATCH/"results_generation.csv"
        with out.open("w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader(); w.writerows(rows)
        print(f"wrote {out}")
    return 0


def repair() -> int:
    rows = []
    repair_root = BATCH/"repair"/SLUG
    if not repair_root.is_dir():
        print(f"no repair workspace at {repair_root}")
        return 1
    for tid in TASKS:
        d = repair_root/tid
        if not d.is_dir():
            continue
        for unit in sorted(d.iterdir()):
            if not unit.is_dir() or not unit.name.startswith("run"):
                continue
            rep = int(unit.name[3:])
            src = unit/TASKS[tid]["impl"]
            logdir = BATCH/"verification"/SLUG/tid/"contract+repair"/f"replicate-{rep:02d}"/"attempt-02"
            row = verify_one(tid, "contract+repair", rep, src, logdir, "attempt-02",
                             dest_arm="contract+repair")
            rows.append(row)
            print(f"{tid}/contract+repair/run{rep}: {row['final']} "
                  f"(visible={row['visible']}, hidden={row['hidden']}, "
                  f"seeds={row['seeds_clean']}/20, probe={row['probe']}, asan={row['asan']}) "
                  f"{row['failure_names'][:120]}", flush=True)
    if rows:
        out = BATCH/"results_repair.csv"
        with out.open("w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader(); w.writerows(rows)
        print(f"wrote {out}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--refcheck", action="store_true")
    ap.add_argument("--repair", action="store_true")
    ap.add_argument("--only", nargs="*", default=None)
    ap.add_argument("--reps", nargs="*", type=int, default=None)
    args = ap.parse_args()
    if args.refcheck:
        return refcheck()
    if args.repair:
        return repair()
    return generation(args.only, args.reps)


if __name__ == "__main__":
    sys.exit(main())
