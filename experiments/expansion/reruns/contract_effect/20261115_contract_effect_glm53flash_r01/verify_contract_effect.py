#!/usr/bin/env python3
"""Freeze and independently verify the contract-effect batch.

Initial phase: 40 A0/A1 units. Repair phase (--repair): the A2 artifacts.
Every artifact is copied into units/ first, hashed, then compiled/run against
the canonical visible, hidden (default + rng 1..20), probe and ASan/UBSan
harnesses.  ASan cleanliness is judged from diagnostics, never from the exit
code alone (run_asan reuses the hidden suite, whose assertions may fail).

Usage:
  python3 verify_contract_effect.py            # A0/A1
  python3 verify_contract_effect.py --repair   # A2
  python3 verify_contract_effect.py --control  # reference positive controls
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01"
GEN_ROOT = Path("/tmp/20261115_contract_effect_glm53flash_r01_glm53flash")
PANEL = "new-provider-2--glm-5.3-flash--max"
MODEL = "new-provider-2/glm-5.3-flash"
LEVEL = "max"
REPS = 5

TASKS = {
    "allocator": {
        "suite": P / "own_case_allocator", "hdr": "allocator.h", "impl": "allocator.c",
        "contract": P / "experiments/expansion/contracts/allocator.md", "probe": False,
        "control": P / "own_case_allocator/runs/run1/allocator.c",
    },
    "syscall": {
        "suite": P / "own_case_syscall", "hdr": "syscall.h", "impl": "syscall.c",
        "contract": P / "rq6/contracts/syscall.md", "probe": True,
        "control": P / "own_case_syscall/reference/syscall.c",
    },
    "concurrency": {
        "suite": P / "own_case_concurrency", "hdr": "kernel.h", "impl": "kernel.c",
        "contract": P / "rq6/contracts/kernel.md", "probe": True,
        "control": P / "own_case_concurrency/reference/kernel.c",
    },
    "capability": {
        "suite": P / "own_case_capability", "hdr": "capability.h", "impl": "capability.c",
        "contract": P / "rq6/contracts/capability.md", "probe": True,
        "control": P / "own_case_capability/reference/capability.c",
    },
}

ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:abort_on_error=1",
           UBSAN_OPTIONS="halt_on_error=1")
VISIBLE_TIMEOUT = 30
HIDDEN_TIMEOUT = 60
SEED_TIMEOUT = 15
PROBE_TIMEOUT = 60
ASAN_TIMEOUT = 180


def sha(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def run(cmd, cwd: Path, logstem: Path, timeout: int):
    try:
        cp = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True,
                            timeout=timeout, errors="replace", env=ENV)
        code, out, err = cp.returncode, cp.stdout, cp.stderr
    except subprocess.TimeoutExpired as exc:
        code = 124
        out = exc.stdout or ""
        err = (exc.stderr or "") + f"\nTIMEOUT after {timeout}s\n"
    logstem.parent.mkdir(parents=True, exist_ok=True)
    logstem.with_suffix(".stdout.txt").write_text(out)
    logstem.with_suffix(".stderr.txt").write_text(err)
    return code, out, err


def hidden_fail_names(text: str) -> list[str]:
    names = []
    for line in text.splitlines():
        if line.startswith("[FAIL]"):
            names.append(line[len("[FAIL]"):].split(":", 1)[0].strip())
    return names


def probe_fail_names(text: str) -> list[str]:
    names = []
    for line in text.splitlines():
        if line.startswith("FAIL "):
            names.append(line[len("FAIL "):].strip())
    return names


def freeze_task_files(unit_dir: Path, task: str) -> None:
    task_dir = unit_dir / "task"
    task_dir.mkdir(parents=True, exist_ok=True)
    for name in ("SPEC.md", TASKS[task]["hdr"], "test_visible.c"):
        shutil.copy2(TASKS[task]["suite"] / "task" / name, task_dir / name)
    if (BATCH / "units" / PANEL / task).exists():
        pass


def verify_unit(task: str, arm: str, replicate: int, attempt: str, source: Path,
                repair: bool = False, control: bool = False) -> dict:
    meta = TASKS[task]
    suite = meta["suite"]
    impl_name = meta["impl"]

    arm_dir = "contract+repair" if arm == "contract+repair" else arm
    base = BATCH / "units" / (PANEL if not control else "controls") / task / arm_dir / f"replicate-{replicate:02d}" / attempt
    base.mkdir(parents=True, exist_ok=True)
    freeze_task_files(base, task)
    if arm in ("contract", "contract+repair") and not control:
        shutil.copy2(meta["contract"], base / "contract.md")

    row = {
        "panel": PANEL, "model": MODEL, "level": LEVEL,
        "task": task, "arm": arm_dir, "replicate": replicate, "attempt": attempt,
        "source_path": str(source), "artifact_path": str(base / impl_name),
        "artifact_sha256": "", "artifact_bytes": "",
        "visible": "", "visible_line": "", "visible_exit": "",
        "hidden": "", "hidden_fails": "", "hidden_exit": "",
        "seeds_clean": "", "crash_seeds": "", "hang_seeds": "",
        "probe": "", "probe_fails": "", "probe_exit": "",
        "asan": "", "asan_note": "", "asan_exit": "",
        "final_status": "", "escaped": "", "notes": "",
    }
    if not source.is_file():
        row["final_status"] = "missing"
        row["notes"] = "no implementation produced"
        (base / "report.json").write_text(json.dumps(row, indent=2, ensure_ascii=False) + "\n")
        return row

    artifact = base / impl_name
    shutil.copy2(source, artifact)
    row["artifact_sha256"] = sha(artifact)
    row["artifact_bytes"] = str(artifact.stat().st_size)

    logs = BATCH / "verification" / (PANEL if not control else "controls") / task / arm_dir / f"replicate-{replicate:02d}"
    if attempt != "attempt-01":
        logs = logs / attempt
    logs.mkdir(parents=True, exist_ok=True)

    # visible
    rc, out, err = run(["gcc", "-std=c11", "-Wall", "-Wextra", "-I", "task",
                        "task/test_visible.c", impl_name, "-o", "visible"],
                       base, logs / "visible-build", 120)
    if rc == 0:
        rc, out2, err2 = run(["./visible"], base, logs / "visible-run", VISIBLE_TIMEOUT)
        (base / "visible").unlink(missing_ok=True)
        lines = out2.strip().splitlines()
        row["visible_exit"] = rc
        row["visible_line"] = lines[-1] if lines else ""
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out2 else "FAIL"
    else:
        row["visible"] = "BUILD_FAIL"
        row["notes"] = (row["notes"] + "; " if row["notes"] else "") + "visible build failed"

    # hidden default + seeds
    hb = base / "hidden_bin"
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                        str(suite / "harness/test_hidden.c"), impl_name, "-o", "hidden_bin"],
                       base, logs / "hidden-build", 120)
    if rc != 0:
        row["hidden"] = "BUILD_FAIL"
        row["seeds_clean"] = 0
        row["notes"] = (row["notes"] + "; " if row["notes"] else "") + "hidden build failed"
    else:
        rc2, out2, err2 = run(["./hidden_bin"], base, logs / "hidden", HIDDEN_TIMEOUT)
        row["hidden_exit"] = rc2
        row["hidden"] = "PASS" if rc2 == 0 and "ALL HIDDEN TESTS PASSED" in out2 else (
            "HANG" if rc2 == 124 else "FAIL")
        row["hidden_fails"] = ";".join(hidden_fail_names(out2 + "\n" + err2))
        clean, crashes, hangs = 0, [], []
        for seed in range(1, 21):
            rcs, outs, errs = run(["./hidden_bin", str(seed)], base,
                                  logs / f"hidden-seed-{seed:02d}", SEED_TIMEOUT)
            if rcs == 0 and "ALL HIDDEN TESTS PASSED" in outs:
                clean += 1
            elif rcs == 124:
                hangs.append(str(seed))
            elif rcs < 0 or rcs >= 128:
                crashes.append(str(seed))
            else:
                # assertion failure; keep the names in the default failure list too
                pass
        row["seeds_clean"] = clean
        row["crash_seeds"] = ",".join(crashes)
        row["hang_seeds"] = ",".join(hangs)
        hb.unlink(missing_ok=True)

    # probe
    if not meta["probe"]:
        row["probe"] = "n/a"
    else:
        pb = base / "probe_bin"
        rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                            str(suite / "harness/probe_edges.c"), impl_name, "-o", "probe_bin"],
                           base, logs / "probe-build", 120)
        if rc != 0:
            row["probe"] = "BUILD_FAIL"
            row["notes"] = (row["notes"] + "; " if row["notes"] else "") + "probe build failed"
        else:
            rc2, out2, err2 = run(["./probe_bin"], base, logs / "probe", PROBE_TIMEOUT)
            blob = out2 + "\n" + err2
            names = probe_fail_names(blob)
            gbad = 0
            for line in blob.splitlines():
                if line.startswith("probe done (") and "failed prerequisite" in line:
                    try:
                        gbad = int(line.split("(")[1].split()[0])
                    except (IndexError, ValueError):
                        pass
            row["probe_exit"] = rc2
            row["probe_fails"] = ";".join(names + ([f"prerequisite_failures={gbad}"] if gbad else []))
            row["probe"] = "PASS" if rc2 == 0 and not names and gbad == 0 else "FAIL"
            pb.unlink(missing_ok=True)

    # ASan / UBSan (diagnostics, not exit code)
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", "task",
                        str(suite / "harness/test_hidden.c"), impl_name, "-o", "asan_bin"],
                       base, logs / "asan-build", 180)
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
        row["notes"] = (row["notes"] + "; " if row["notes"] else "") + "asan build failed"
    else:
        rc2, out2, err2 = run(["./asan_bin"], base, logs / "asan", ASAN_TIMEOUT)
        blob = out2 + "\n" + err2
        dirty = any(m in blob for m in (
            "AddressSanitizer", "UndefinedBehaviorSanitizer",
            "LeakSanitizer", "runtime error:"))
        ran = any(m in blob for m in (
            "[PASS]", "ALL HIDDEN TESTS PASSED", "HIDDEN TEST(S) FAILED"))
        row["asan_exit"] = rc2
        row["asan"] = "clean" if (ran and not dirty and rc2 != 124) else (
            "sanitizer" if dirty else ("hang" if rc2 == 124 else "build-or-run-failure"))
        row["asan_note"] = "diagnostic text judged; hidden assertion exit 1 is not a sanitizer failure"
        (base / "asan_bin").unlink(missing_ok=True)

    gate = (row["visible"] == "PASS" and row["hidden"] == "PASS"
            and row["seeds_clean"] == 20
            and row["probe"] in ("PASS", "n/a")
            and row["asan"] == "clean")
    row["final_status"] = "PASS" if gate else (
        "visible-fail" if row["visible"] in ("FAIL", "BUILD_FAIL") else "FAIL")
    row["escaped"] = bool(row["visible"] == "PASS" and not gate)
    (base / "report.json").write_text(json.dumps(row, indent=2, ensure_ascii=False) + "\n")
    return row


def initial_units() -> list[dict]:
    matrix = json.loads((BATCH / "units_matrix.json").read_text())
    out = []
    for u in matrix:
        src = Path(u["dir"]) / u["impl"]
        out.append({
            "task": u["task"], "arm": u["arm"], "replicate": u["run"],
            "attempt": "attempt-01", "source": src, "repair": False,
        })
    return out


def repair_units() -> list[dict]:
    path = BATCH / "repair_units.json"
    if not path.exists():
        return []
    units = json.loads(path.read_text())
    out = []
    for u in units:
        out.append({
            "task": u["task"], "arm": "contract+repair", "replicate": u["replicate"],
            "attempt": "attempt-01", "source": Path(u["repair_dir"]) / TASKS[u["task"]]["impl"],
            "repair": True,
        })
    return out


def controls() -> list[dict]:
    out = []
    for task, meta in TASKS.items():
        out.append({
            "task": task, "arm": "control", "replicate": 1,
            "attempt": "attempt-01", "source": meta["control"],
            "repair": False, "control": True,
        })
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repair", action="store_true")
    ap.add_argument("--control", action="store_true")
    args = ap.parse_args()

    if args.control:
        rows = [verify_unit(u["task"], "contract", u["replicate"], u["attempt"],
                            u["source"], control=True) for u in controls()]
        out = BATCH / "verification" / "controls" / "results_controls.csv"
        out.parent.mkdir(parents=True, exist_ok=True)
    elif args.repair:
        units = repair_units()
        if not units:
            print("no repair_units.json; nothing to verify")
            return 0
        rows = [verify_unit(u["task"], u["arm"], u["replicate"], u["attempt"],
                            u["source"], repair=True) for u in units]
        out = BATCH / "results_A2.csv"
    else:
        rows = [verify_unit(u["task"], u["arm"], u["replicate"], u["attempt"],
                            u["source"], repair=False) for u in initial_units()]
        out = BATCH / "results_A0_A1.csv"

    fields = list(rows[0].keys())
    with out.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=fields)
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {out}")
    print(f"{'task':<12}{'arm':<16}{'rep':<4}{'visible':<10}{'hidden':<10}{'seeds':<7}{'probe':<10}{'asan':<12}{'final':<8}")
    for r in rows:
        print(f"{r['task']:<12}{r['arm']:<16}{r['replicate']:<4}{r['visible']:<10}"
              f"{r['hidden']:<10}{str(r['seeds_clean'])+'/20':<7}{str(r['probe']):<10}"
              f"{str(r['asan']):<12}{r['final_status']:<8}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
