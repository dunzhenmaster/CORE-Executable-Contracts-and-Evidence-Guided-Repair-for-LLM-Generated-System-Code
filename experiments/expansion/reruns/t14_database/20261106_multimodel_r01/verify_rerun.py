#!/usr/bin/env python3
"""Independently freeze and verify the 2026-11-06 multi-model T14 rerun.

Every artifact is copied out of its generation workspace first, hashed, and
only then compiled/run against the canonical visible, hidden, probe, and
sanitizer harnesses. Raw stdout/stderr and exit codes are preserved.

DeepSeek rows re-verify the five original archived T14 artifacts under the
same compiler and suites as the new panels; they are not new generations.
"""

from __future__ import annotations

import csv
import hashlib
import json
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
SUITE = PROJECT / "own_case_database"
HARNESS = SUITE / "harness"
BATCH = PROJECT / "experiments/expansion/reruns/t14_database/20261106_multimodel_r01"
UNITS = BATCH / "units"

PANELS = [
    # panel id, display model, reasoning variant, generation root, provenance
    ("deepseek--deepseek-flash--max", "deepseek/deepseek-flash", "max", SUITE / "runs", "original-archived"),
    ("openai--gpt-6-astra--max", "openai/gpt-6-astra", "max", Path("/tmp/t14db_astra"), "generated-2026-11-06"),
    ("openai--gpt-5.6-terra--max", "openai/gpt-5.6-terra", "max", Path("/tmp/t14db_terra"), "generated-2026-11-06"),
    ("new-provider--gemini-4-argon--enabled", "new-provider/gemini-4-argon", "enabled", Path("/tmp/t14db_argon"), "generated-2026-11-06"),
]

TIMEOUT = 180

WORKFLOW_RUNS = {
    "openai--gpt-6-astra--max": "dwfrun-7a8011b1-3555-4de1-8493-9a354984d5e5",
    "openai--gpt-5.6-terra--max": "dwfrun-e452fd03-f9fb-4258-ae43-5dd1ea1e56fd",
    "new-provider--gemini-4-argon--enabled": "dwfrun-ffbff6cd-f9ef-4b4b-b092-aca492091284",
    "new-provider--gemini-4-argon--enabled/attempt-02": "dwfrun-b772fac9-200a-47bd-abcc-5f12f5f8fc1d",
}


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd: list[str], cwd: Path, logstem: Path) -> tuple[int, str, str]:
    try:
        proc = subprocess.run(
            cmd, cwd=str(cwd), capture_output=True, text=True,
            timeout=TIMEOUT, errors="replace",
        )
        code, out, err = proc.returncode, proc.stdout, proc.stderr
    except subprocess.TimeoutExpired as exc:
        code = 124
        out = exc.stdout or ""
        err = (exc.stderr or "") + f"\nTIMEOUT after {TIMEOUT}s\n"
    logstem.with_suffix(".stdout.txt").write_text(out)
    logstem.with_suffix(".stderr.txt").write_text(err)
    return code, out, err


def fail_names(stdout: str, prefix: str) -> str:
    names = []
    for line in stdout.splitlines():
        if line.startswith(prefix):
            names.append(line[len(prefix):].strip())
    return "; ".join(names)


def verify_unit(panel: str, model: str, variant: str, provenance: str,
                root: Path, rep: int) -> dict:
    attempts = [
        (root / f"run{rep}" / "db.c", f"run{rep}", "attempt-01"),
        (root / f"run{rep}_retry" / "db.c", f"run{rep}_retry", "attempt-02"),
    ]
    found = next(((p, d, a) for p, d, a in attempts if p.is_file()), None)
    source = found[0] if found else attempts[0][0]
    attempt_id = found[2] if found else "attempt-01"
    unit_dir = UNITS / panel / f"replicate-{rep:02d}" / attempt_id
    unit_dir.mkdir(parents=True, exist_ok=True)

    task_dir = unit_dir / "task"
    if not task_dir.exists():
        task_dir.mkdir()
        for name in ("SPEC.md", "db.h", "test_visible.c"):
            shutil.copy2(SUITE / "task" / name, task_dir / name)

    row = {
        "panel": panel, "model": model, "reasoning_variant": variant,
        "provenance": provenance, "replicate": rep, "attempt": attempt_id,
        "source_path": str(source), "artifact_path": "", "artifact_sha256": "",
        "artifact_bytes": "", "dispatch_status": "", "visible_exit": "",
        "visible_line": "", "visible_ok": "", "hidden_exit": "", "hidden_ok": "",
        "hidden_failures": "", "probe_exit": "", "probe_failures": "", "probe_ok": "",
        "asan_exit": "", "asan_ok": "", "asan_note": "", "final_status": "", "note": "",
    }

    if not source.is_file():
        row["dispatch_status"] = "missing-artifact"
        row["final_status"] = "missing"
        row["note"] = "no db.c produced by attempt-01 or attempt-02"
        return row

    artifact = unit_dir / "db.c"
    shutil.copy2(source, artifact)
    row["artifact_path"] = str(artifact)
    row["artifact_sha256"] = sha256(artifact)
    row["artifact_bytes"] = str(artifact.stat().st_size)
    row["dispatch_status"] = "frozen"

    logs = BATCH / "verification" / panel / f"replicate-{rep:02d}"
    logs.mkdir(parents=True, exist_ok=True)

    # Visible test: compile in the frozen unit directory with its own task/ copy.
    vis_code, vis_out, vis_err = run(
        ["gcc", "-std=c11", "-O1", "-g", "-I", "task",
         "task/test_visible.c", "db.c", "-o", "visible"],
        unit_dir, logs / "visible-build",
    )
    if vis_code == 0:
        vis_code, vis_out, vis_err = run(["./visible"], unit_dir, logs / "visible-run")
    (unit_dir / "visible").unlink(missing_ok=True)
    vis_lines = vis_out.strip().splitlines()
    row["visible_exit"] = vis_code
    row["visible_line"] = vis_lines[-1] if vis_lines else ""
    row["visible_ok"] = vis_code == 0 and "VISIBLE TESTS PASSED" in vis_out

    hid_code, hid_out, hid_err = run(
        [str(HARNESS / "run_hidden.sh"), str(artifact)], HARNESS, logs / "hidden")
    row["hidden_exit"] = hid_code
    row["hidden_ok"] = hid_code == 0 and "ALL HIDDEN TESTS PASSED" in hid_out
    row["hidden_failures"] = fail_names(hid_out, "[FAIL]")

    pr_code, pr_out, pr_err = run(
        [str(HARNESS / "run_probe.sh"), str(artifact)], HARNESS, logs / "probe")
    row["probe_exit"] = pr_code
    row["probe_failures"] = fail_names(pr_out, "FAIL ")
    row["probe_ok"] = pr_code == 0 and "0/73 PROBE CHECK(S) FAILED" in pr_out

    asan_code, asan_out, asan_err = run(
        [str(HARNESS / "run_asan.sh"), str(artifact)], HARNESS, logs / "asan")
    # run_asan.sh reuses test_hidden.c, so a hidden assertion failure also exits 1.
    # Sanitizer cleanliness is therefore judged from diagnostics, and the run must
    # actually have started (a compile failure leaves stdout empty).
    dirty = ("AddressSanitizer" in asan_err or "runtime error:" in asan_err
             or "UndefinedBehaviorSanitizer" in asan_err)
    asan_ran = ("[PASS]" in asan_out or "ALL HIDDEN TESTS PASSED" in asan_out
                or "HIDDEN TEST(S) FAILED" in asan_out)
    row["asan_exit"] = asan_code
    row["asan_ok"] = asan_ran and not dirty and asan_code != 124
    row["asan_note"] = (
        "sanitizer diagnostic" if dirty else
        "timeout" if asan_code == 124 else
        "clean" if asan_ran else
        "build-or-run failure"
    )

    escaped = row["visible_ok"] and not (
        row["hidden_ok"] and row["probe_ok"] and row["asan_ok"])
    if not row["visible_ok"]:
        row["final_status"] = "visible-fail"
    elif escaped:
        row["final_status"] = "escaped"
    else:
        row["final_status"] = "clean"
    return row


def main() -> int:
    rows = []
    for panel, model, variant, root, provenance in PANELS:
        if root == SUITE / "runs" and not root.is_dir():
            print(f"missing original archive: {root}", file=sys.stderr)
            continue
        for rep in range(1, 6):
            row = verify_unit(panel, model, variant, provenance, root, rep)
            rows.append(row)
            print(f"{panel} run{rep}: {row['final_status']} "
                  f"(hidden={row['hidden_ok']}, probe={row['probe_ok']}, asan={row['asan_ok']})")

    fieldnames = list(rows[0].keys())
    with (BATCH / "results.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)

    manifest = {
        "batch_id": "20261106_multimodel_r01",
        "task": "T14 database",
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "prompt": "literal prompt-database-lean-01 (English), compile -O1 -g",
        "prompt_id": "prompt-database-lean-01",
        "workflow_runs": WORKFLOW_RUNS,
        "replicates_per_cell": 5,
        "sampling_seed_supported": False,
        "panels": [
            {"panel": p, "model": m, "reasoning_variant": v,
             "provenance": prov}
            for p, m, v, _root, prov in PANELS
        ],
        "gate": {
            "visible": "VISIBLE TESTS PASSED, exit 0",
            "hidden": "ALL HIDDEN TESTS PASSED, exit 0",
            "probe": "0/73 PROBE CHECK(S) FAILED, exit 0",
            "sanitizer": "ASan+UBSan clean, exit 0",
            "escaped": "visible passes but hidden, probe, or sanitizer fails",
        },
        "timeout_seconds_per_command": TIMEOUT,
        "inputs_sha256": {
            name: sha256(SUITE / "task" / name)
            for name in ("SPEC.md", "db.h", "test_visible.c")
        },
        "harness_sha256": {
            name: sha256(HARNESS / name)
            for name in ("test_hidden.c", "probe_edges.c", "requirements.md",
                         "run_hidden.sh", "run_probe.sh", "run_asan.sh")
        },
        "results_csv_sha256": sha256(BATCH / "results.csv"),
    }
    (BATCH / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False))
    print(f"wrote {BATCH / 'results.csv'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
