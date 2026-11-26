#!/usr/bin/env python3
"""Freeze and independently verify the gpt-6.1-sol contract-effect batch.

Since 2026-11-17 (DEVIATIONS D8) all 40 units come from a single model:
  - openai/gpt-6.1-sol$enabled, generated under /tmp/20261116_contract_effect_gpt61sol_r01
    (37 units) and /tmp/20261117_gpt61sol_replace_astra (3 replacement units).
The batch originally reused 3 gpt-6-astra artifacts; those were regenerated with
the same model/prompts and the originals archived in archive_astra_replaced_20261117/.

Every artifact is copied into units/gpt-family/... first, hashed, then run
against the canonical visible / hidden (default + rng 1..20) / probe / ASan
harnesses.  ASan cleanliness is judged from diagnostics, never from exit code.

Usage:
  python3 verify_gpt_contract.py            # A0/A1 (40 units)
  python3 verify_gpt_contract.py --repair   # A2
  python3 verify_gpt_contract.py --control  # reference positive controls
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
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_gpt61sol_r01"
GEN_ROOT = Path("/tmp/20261116_contract_effect_gpt61sol_r01")
PANEL = "gpt-family"
MODEL = "openai/gpt-6.1-sol$enabled (40 units; single-model panel since 2026-11-17)"
LEVEL = "enabled"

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
VTO, HTO, STO, PTO, ATO = 30, 60, 15, 60, 180


def sha(path: Path) -> str:
    h = hashlib.sha256()
    h.update(path.read_bytes())
    return h.hexdigest()


def run(cmd, cwd, logstem: Path, timeout: int):
    try:
        cp = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True,
                            timeout=timeout, errors="replace", env=ENV)
        return cp.returncode, cp.stdout, cp.stderr
    except subprocess.TimeoutExpired as exc:
        return 124, exc.stdout or "", (exc.stderr or "") + f"\nTIMEOUT after {timeout}s\n"


def write_logs(logstem: Path, code: int, out: str, err: str):
    logstem.parent.mkdir(parents=True, exist_ok=True)
    logstem.with_suffix(".stdout.txt").write_text(out)
    logstem.with_suffix(".stderr.txt").write_text(err)
    logstem.with_suffix(".exit").write_text(str(code))


def hidden_names(text: str) -> list[str]:
    return [ln[len("[FAIL]"):].split(":", 1)[0].strip()
            for ln in text.splitlines() if ln.startswith("[FAIL]")]


def probe_info(text: str) -> tuple[list[str], int]:
    names = [ln[len("FAIL "):].strip() for ln in text.splitlines() if ln.startswith("FAIL ")]
    gbad = 0
    for line in text.splitlines():
        if line.startswith("probe done (") and "failed prerequisite" in line:
            try:
                gbad = int(line.split("(")[1].split()[0])
            except (IndexError, ValueError):
                pass
    return names, gbad


def verify_unit(task: str, arm: str, replicate: int, source_desc: dict,
                source_file: Path, control: bool = False) -> dict:
    meta = TASKS[task]
    suite = meta["suite"]
    impl = meta["impl"]
    arm_dir = arm
    base = (BATCH / "units" / PANEL / task / arm_dir /
            f"replicate-{replicate:02d}" / "attempt-01" if not control else
            BATCH / "verification" / "controls" / task / "attempt-01")
    base.mkdir(parents=True, exist_ok=True)
    task_dir = base / "task"
    task_dir.mkdir(parents=True, exist_ok=True)
    for n in ("SPEC.md", meta["hdr"], "test_visible.c"):
        shutil.copy2(suite / "task" / n, task_dir / n)
    if arm in ("contract", "contract+repair") and not control:
        shutil.copy2(meta["contract"], base / "contract.md")

    row = {
        "panel": PANEL, "task": task, "arm": arm_dir, "replicate": replicate,
        "source": source_desc.get("source", ""), "gen_model": source_desc.get("gen_model", ""),
        "source_path": str(source_file), "artifact_path": str(base / impl),
        "artifact_sha256": "", "artifact_bytes": "",
        "visible": "", "visible_line": "",
        "hidden": "", "hidden_fails": "",
        "seeds_clean": "", "crash_seeds": "", "hang_seeds": "",
        "probe": "", "probe_fails": "",
        "asan": "", "asan_note": "diagnostic text judged",
        "final": "", "escaped": "", "notes": source_desc.get("notes", ""),
    }
    if not source_file.is_file():
        row["final"] = "missing"
        row["notes"] += "; missing artifact"
        (base / "report.json").write_text(json.dumps(row, indent=2, ensure_ascii=False) + "\n")
        return row

    artifact = base / impl
    shutil.copy2(source_file, artifact)
    row["artifact_sha256"] = sha(artifact)
    row["artifact_bytes"] = str(artifact.stat().st_size)

    logs = (BATCH / "verification" / PANEL / task / arm_dir / f"replicate-{replicate:02d}") \
        if not control else (BATCH / "verification" / "controls" / task)
    logs.mkdir(parents=True, exist_ok=True)

    # visible
    rc, out, err = run(["gcc", "-std=c11", "-Wall", "-Wextra", "-I", "task",
                        "task/test_visible.c", impl, "-o", "visible"],
                       base, logs / "visible-build", 120)
    if rc == 0:
        rc, out, err = run(["./visible"], base, logs / "visible-run", VTO)
        (base / "visible").unlink(missing_ok=True)
        lines = out.strip().splitlines()
        row["visible"] = "PASS" if rc == 0 and "VISIBLE TESTS PASSED" in out else (
            "HANG" if rc == 124 else "FAIL")
        row["visible_line"] = lines[-1] if lines else ""
    else:
        row["visible"] = "BUILD_FAIL"

    # hidden default + rng 1..20
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                        str(suite / "harness/test_hidden.c"), impl, "-o", "hidden_bin"],
                       base, logs / "hidden-build", 120)
    if rc != 0:
        row["hidden"] = "BUILD_FAIL"
        row["seeds_clean"] = 0
    else:
        rc, out, err = run(["./hidden_bin"], base, logs / "hidden", HTO)
        write_logs(logs / "hidden", rc, out, err)
        row["hidden"] = "PASS" if rc == 0 and "ALL HIDDEN TESTS PASSED" in out else (
            "HANG" if rc == 124 else "FAIL")
        row["hidden_fails"] = ";".join(hidden_names(out + "\n" + err))
        clean, crashes, hangs = 0, [], []
        for s in range(1, 21):
            rc2, out2, err2 = run(["./hidden_bin", str(s)], base, logs / f"seed-{s:02d}", STO)
            if rc2 == 0 and "ALL HIDDEN TESTS PASSED" in out2:
                clean += 1
            elif rc2 == 124:
                hangs.append(str(s))
            elif rc2 < 0 or rc2 >= 128:
                crashes.append(str(s))
        row["seeds_clean"] = clean
        row["crash_seeds"] = ",".join(crashes)
        row["hang_seeds"] = ",".join(hangs)
        (base / "hidden_bin").unlink(missing_ok=True)

    # probe
    if not meta["probe"]:
        row["probe"] = "n/a"
    else:
        rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-I", "task",
                            str(suite / "harness/probe_edges.c"), impl, "-o", "probe_bin"],
                           base, logs / "probe-build", 120)
        if rc != 0:
            row["probe"] = "BUILD_FAIL"
        else:
            rc2, out2, err2 = run(["./probe_bin"], base, logs / "probe", PTO)
            write_logs(logs / "probe", rc2, out2, err2)
            names, gbad = probe_info(out2 + "\n" + err2)
            row["probe_fails"] = ";".join(names + ([f"prereq={gbad}"] if gbad else []))
            row["probe"] = "PASS" if rc2 == 0 and not names and gbad == 0 else "FAIL"
            (base / "probe_bin").unlink(missing_ok=True)

    # ASan / UBSan
    rc, out, err = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", "task",
                        str(suite / "harness/test_hidden.c"), impl, "-o", "asan_bin"],
                       base, logs / "asan-build", 180)
    if rc != 0:
        row["asan"] = "BUILD_FAIL"
    else:
        rc2, out2, err2 = run(["./asan_bin"], base, logs / "asan", ATO)
        write_logs(logs / "asan", rc2, out2, err2)
        blob = out2 + "\n" + err2
        dirty = any(m in blob for m in ("AddressSanitizer", "UndefinedBehaviorSanitizer",
                                        "LeakSanitizer", "runtime error:"))
        ran = any(m in blob for m in ("[PASS]", "ALL HIDDEN TESTS PASSED", "HIDDEN TEST(S) FAILED"))
        row["asan"] = "clean" if (ran and not dirty and rc2 != 124) else (
            "sanitizer" if dirty else ("hang" if rc2 == 124 else "build-or-run-failure"))
        (base / "asan_bin").unlink(missing_ok=True)

    gate = (row["visible"] == "PASS" and row["hidden"] == "PASS"
            and row["seeds_clean"] == 20 and row["probe"] in ("PASS", "n/a")
            and row["asan"] == "clean")
    row["final"] = "PASS" if gate else (
        "visible-fail" if row["visible"] in ("FAIL", "BUILD_FAIL") else "FAIL")
    row["escaped"] = bool(row["visible"] == "PASS" and not gate)
    (base / "report.json").write_text(json.dumps(row, indent=2, ensure_ascii=False) + "\n")
    return row


def matrix_units() -> list[dict]:
    matrix = json.loads((BATCH / "units_matrix.json").read_text())
    out = []
    for u in matrix:
        if u["source"] == "gpt-6.1-sol-generated":
            src = Path(u["dir"]) / u["impl"]
        else:  # legacy branch; no such rows remain after the 2026-11-17 replacement
            src = Path(u["src_path"])
        out.append({
            "task": u["task"], "arm": u["arm"], "replicate": u["run"],
            "source": u["source"], "gen_model": u["gen_model"],
            "notes": u.get("workspace_notes", ""), "file": src,
        })
    return out


def repair_units() -> list[dict]:
    p = BATCH / "repair_units.json"
    if not p.exists():
        return []
    return json.loads(p.read_text())


def controls() -> list[dict]:
    return [{"task": t, "arm": "contract", "replicate": 1,
             "source": "reference-control", "gen_model": "reference",
             "notes": "", "file": m["control"]}
            for t, m in TASKS.items()]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repair", action="store_true")
    ap.add_argument("--control", action="store_true")
    args = ap.parse_args()

    if args.control:
        items = [verify_unit(u["task"], "control", 1,
                             {"source": "reference-control", "gen_model": "reference"},
                             u["file"], control=True) for u in controls()]
        out = BATCH / "verification" / "controls" / "results_controls.csv"
        out.parent.mkdir(parents=True, exist_ok=True)
    elif args.repair:
        items = []
        for u in repair_units():
            items.append(verify_unit(
                u["task"], "contract+repair", u["replicate"],
                {"source": "gpt-6.1-sol-repair", "gen_model": "openai/gpt-6.1-sol$enabled",
                 "notes": "A2 repair of A1 failure"},
                Path(u["repair_dir"]) / TASKS[u["task"]]["impl"]))
        out = BATCH / "results_A2.csv"
    else:
        items = [verify_unit(u["task"], u["arm"], u["replicate"],
                             {"source": u["source"], "gen_model": u["gen_model"],
                              "notes": u["notes"]}, u["file"])
                 for u in matrix_units()]
        out = BATCH / "results_A0_A1.csv"

    if not items:
        print("no units to verify")
        return 0
    with out.open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(items[0]))
        w.writeheader()
        w.writerows(items)
    print(f"wrote {out} ({len(items)} rows)")
    print(f"{'task':<12}{'arm':<18}{'rep':<4}{'visible':<10}{'hidden':<10}"
          f"{'seeds':<7}{'probe':<10}{'asan':<10}{'final':<10}{'source'}")
    for r in items:
        print(f"{r['task']:<12}{r['arm']:<18}{r['replicate']:<4}{r['visible']:<10}"
              f"{r['hidden']:<10}{str(r['seeds_clean'])+'/20':<7}{str(r['probe']):<10}"
              f"{str(r['asan']):<10}{r['final']:<10}{r['source']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())