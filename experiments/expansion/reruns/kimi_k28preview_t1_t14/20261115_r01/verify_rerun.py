#!/usr/bin/env python3
"""Independently freeze and verify the 2026-11-15 Kimi K2.8 preview T1-T14 rerun.

Every artifact is copied out of its generation workspace first, hashed, and
only then compiled/run against the canonical visible, hidden, probe and
sanitizer harnesses. Raw stdout/stderr and exit codes are preserved.

Gates:
  visible : exit 0 and "VISIBLE TESTS PASSED"
  hidden  : exit 0 and "ALL HIDDEN TESTS PASSED" (default seed), plus seeds
            1..20 for the eight rng-driven suites; any failing seed fails it
  probe   : no "FAIL " line, no "SKIP " line, and exit 0 (T1 has no probe)
  asan    : sanitizer diagnostics in stderr are failures; a hidden assertion
            failure alone is not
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
BATCH = PROJECT / "experiments/expansion/reruns/kimi_k28preview_t1_t14/20261115_r01"
GEN_ROOT = Path("/tmp/kimi_gen_20261115")
UNITS = BATCH / "units"
VERIF = BATCH / "verification"

SEED_SUITES = {
    "t1_allocator", "t2_scheduler", "t3_syscall", "t4_concurrency",
    "t5_devdrv", "t5b_devdrv_thin", "t6_capability", "t7_wmem",
}

# panel id, suite directory, header, source file
PANELS = [
    ("t1_allocator", "own_case_allocator", "allocator.h", "allocator.c"),
    ("t2_scheduler", "own_case_scheduler", "scheduler.h", "scheduler.c"),
    ("t3_syscall", "own_case_syscall", "syscall.h", "syscall.c"),
    ("t4_concurrency", "own_case_concurrency", "kernel.h", "kernel.c"),
    ("t5_devdrv", "own_case_devdrv", "cachedev.h", "cachedev.c"),
    ("t5b_devdrv_thin", "own_case_devdrv_thin", "cachedev.h", "cachedev.c"),
    ("t6_capability", "own_case_capability", "capability.h", "capability.c"),
    ("t7_wmem", "own_case_wmem", "wmem.h", "wmem.c"),
    ("t8_bootloader", "own_case_bootloader", "boot.h", "boot.c"),
    ("t9_filesystem", "own_case_filesystem", "fs.h", "fs.c"),
    ("t10_netstack", "own_case_netstack", "net.h", "net.c"),
    ("t11_hwctl", "own_case_hwctl", "hc.h", "hc.c"),
    ("t12_compiler", "own_case_compiler", "as.h", "as.c"),
    ("t13_runtime", "own_case_runtime", "vm.h", "vm.c"),
    ("t14_database", "own_case_database", "db.h", "db.c"),
]

TIMEOUT = 240
SEED_TIMEOUT = 150


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run_raw(cmd: list[str], cwd: Path, timeout: int = TIMEOUT) -> tuple[int, str, str]:
    """Like run(), but the caller decides where the output goes."""
    try:
        proc = subprocess.run(
            cmd, cwd=str(cwd), capture_output=True, text=True,
            timeout=timeout, errors="replace",
        )
        return proc.returncode, proc.stdout, proc.stderr
    except subprocess.TimeoutExpired as exc:
        out = exc.stdout or ""
        err = exc.stderr or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        return 124, out, err + f"\nTIMEOUT after {timeout}s\n"


def run(cmd: list[str], cwd: Path, logstem: Path, timeout: int = TIMEOUT) -> tuple[int, str, str]:
    try:
        proc = subprocess.run(
            cmd, cwd=str(cwd), capture_output=True, text=True,
            timeout=timeout, errors="replace",
        )
        code, out, err = proc.returncode, proc.stdout, proc.stderr
    except subprocess.TimeoutExpired as exc:
        code = 124
        out = exc.stdout or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        err = exc.stderr or ""
        if isinstance(err, bytes):
            err = err.decode("utf-8", "replace")
        err += f"\nTIMEOUT after {timeout}s\n"
    logstem.with_suffix(".stdout.txt").write_text(out)
    logstem.with_suffix(".stderr.txt").write_text(err)
    return code, out, err


def failures_of(stdout: str, prefix: str = "FAIL ") -> list[str]:
    return [line[len(prefix):].strip() for line in stdout.splitlines()
            if line.startswith(prefix)]


def hidden_blocks(stdout: str) -> list[tuple[str, str]]:
    """Split a run_hidden.sh seed-scan output into (seed-or-default, block)."""
    blocks: list[tuple[str, str]] = []
    current_label, buf = "default", []
    for line in stdout.splitlines():
        if line.startswith("--- rng seed ") or line.startswith("--- seed "):
            if buf:
                blocks.append((current_label, "\n".join(buf)))
            current_label = line.strip()
            buf = []
        else:
            buf.append(line)
    if buf:
        blocks.append((current_label, "\n".join(buf)))
    return blocks


def probe_failed(stdout: str) -> tuple[list[str], list[str], int]:
    fails = failures_of(stdout)
    skips = failures_of(stdout, "SKIP ")
    passes = [line for line in stdout.splitlines() if line.startswith("PASS ")]
    return fails, skips, len(passes)


def verify_unit(panel: str, suite_name: str, header: str, source_name: str,
                rep: int) -> dict:
    suite = PROJECT / suite_name
    harness = suite / "harness"
    gen_source = GEN_ROOT / panel / f"run{rep}" / source_name
    unit_dir = UNITS / panel / f"replicate-{rep:02d}"
    logs = VERIF / panel / f"replicate-{rep:02d}"

    row = {
        "panel": panel, "suite": suite_name, "replicate": rep,
        "model": "new-provider-2/kimi-k2.8-preview",
        "reasoning_variant": "enabled",
        "source_path": str(gen_source),
        "artifact_path": "", "artifact_sha256": "", "artifact_bytes": "",
        "dispatch_status": "", "visible_exit": "", "visible_line": "",
        "visible_ok": "", "hidden_exit": "", "hidden_ok": "",
        "hidden_failures": "", "hidden_seed_ok": "", "hidden_seed_failures": "",
        "probe_checks": "", "probe_failures": "", "probe_ok": "",
        "asan_exit": "", "asan_ok": "", "asan_note": "",
        "final_status": "", "note": "",
    }

    if not gen_source.is_file():
        row["dispatch_status"] = "missing-artifact"
        row["final_status"] = "missing"
        row["note"] = f"no {source_name} produced in {gen_source}"
        return row

    unit_dir.mkdir(parents=True, exist_ok=True)
    task_dst = unit_dir / "task"
    if not task_dst.exists():
        task_dst.mkdir()
        for name in ("SPEC.md", header, "test_visible.c"):
            shutil.copy2(suite / "task" / name, task_dst / name)
    artifact = unit_dir / source_name
    shutil.copy2(gen_source, artifact)
    row["artifact_path"] = str(artifact)
    row["artifact_sha256"] = sha256(artifact)
    row["artifact_bytes"] = str(artifact.stat().st_size)
    row["dispatch_status"] = "frozen"
    logs.mkdir(parents=True, exist_ok=True)

    # visible
    vis_code, vis_out, _ = run(
        ["gcc", "-std=c11", "-O1", "-g", "-I", "task",
         "task/test_visible.c", source_name, "-o", "visible"],
        unit_dir, logs / "visible-build",
    )
    if vis_code == 0:
        vis_code, vis_out, _ = run(["./visible"], unit_dir, logs / "visible-run")
    (unit_dir / "visible").unlink(missing_ok=True)
    vis_lines = vis_out.strip().splitlines()
    row["visible_exit"] = vis_code
    row["visible_line"] = vis_lines[-1] if vis_lines else ""
    row["visible_ok"] = vis_code == 0 and "VISIBLE TESTS PASSED" in vis_out

    # hidden, default seed
    hid_code, hid_out, _ = run(
        [str(harness / "run_hidden.sh"), str(artifact)], harness, logs / "hidden",
    )
    row["hidden_exit"] = hid_code
    row["hidden_ok"] = hid_code == 0 and "ALL HIDDEN TESTS PASSED" in hid_out
    row["hidden_failures"] = "; ".join(failures_of(hid_out, "[FAIL]"))

    # hidden, seeds 1..20 for the rng-driven suites; stop at the first failing
    # seed so a hanging artifact cannot burn twenty timeouts.
    if panel in SEED_SUITES:
        seed_fail: list[str] = []
        seed_bad: list[str] = []
        seed_log: list[str] = []
        scanned = 0
        for seed in range(1, 21):
            seed_code, seed_out, seed_err = run_raw(
                [str(harness / "run_hidden.sh"), str(artifact), str(seed)],
                harness, timeout=SEED_TIMEOUT,
            )
            scanned = seed
            seed_log.append(f"===== seed {seed} (exit {seed_code}) =====\n"
                            f"{seed_out}{seed_err}")
            block_fails = failures_of(seed_out, "[FAIL]")
            if seed_code != 0 or block_fails or "ALL HIDDEN TESTS PASSED" not in seed_out:
                seed_bad.append(f"seed {seed}" + (" (timeout)" if seed_code == 124 else ""))
                seed_fail.extend(f"seed {seed}: {f}" for f in block_fails)
                break
        (logs / "hidden-seeds.stdout.txt").write_text("\n".join(seed_log))
        (logs / "hidden-seeds.stderr.txt").write_text("")
        row["hidden_seed_ok"] = not seed_bad
        row["hidden_seed_failures"] = "; ".join(seed_fail)
        row["note"] = "" if row["hidden_seed_ok"] else (
            f"seed-fail: {'; '.join(seed_bad)} (scanned {scanned})")
    else:
        row["hidden_seed_ok"] = "n/a"
        row["hidden_seed_failures"] = ""

    # probe
    probe_src = harness / "probe_edges.c"
    if probe_src.is_file():
        probe_bin = f"/tmp/probe_kimi_{panel}_{rep}"
        pr_code, pr_out, _ = run(
            ["gcc", "-std=c11", "-Wall", "-Wextra", "-O1", "-g", "-I../task",
             "probe_edges.c", str(artifact), "-o", probe_bin],
            harness, logs / "probe-build",
        )
        if pr_code == 0:
            pr_code, pr_out, _ = run([probe_bin], harness, logs / "probe-run")
            Path(probe_bin).unlink(missing_ok=True)
        probe_fails, probe_skips, probe_passes = probe_failed(pr_out)
        row["probe_checks"] = str(probe_passes)
        row["probe_failures"] = "; ".join(probe_fails + probe_skips)
        row["probe_ok"] = pr_code == 0 and not probe_fails and not probe_skips
    else:
        row["probe_checks"] = "n/a"
        row["probe_ok"] = "no-probe"

    # ASan/UBSan
    asan_code, asan_out, asan_err = run(
        [str(harness / "run_asan.sh"), str(artifact)], harness, logs / "asan",
    )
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
        row["hidden_ok"] and row["hidden_seed_ok"] in (True, "n/a")
        and row["probe_ok"] in (True, "no-probe") and row["asan_ok"])
    if not row["visible_ok"]:
        row["final_status"] = "visible-fail"
    elif escaped:
        row["final_status"] = "escaped"
    else:
        row["final_status"] = "clean"
    return row


def main() -> int:
    rows = []
    for panel, suite_name, header, source_name in PANELS:
        for rep in range(1, 6):
            row = verify_unit(panel, suite_name, header, source_name, rep)
            rows.append(row)
            print(f"{panel} run{rep}: {row['final_status']} "
                  f"(visible={row['visible_ok']}, hidden={row['hidden_ok']}, "
                  f"seeds={row['hidden_seed_ok']}, probe={row['probe_ok']}, "
                  f"asan={row['asan_ok']})", flush=True)

    fieldnames = list(rows[0].keys())
    with (BATCH / "results.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)

    manifest = {
        "batch_id": "20261115_r01",
        "generated_at_utc": datetime.now(timezone.utc).isoformat(),
        "model": "new-provider-2/kimi-k2.8-preview",
        "reasoning_variant": "enabled",
        "prompt": "prompt-kimi-panel-01 (English thin prompt, see PROMPT.md)",
        "compiler": "gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0",
        "panels": [],
        "units": [
            {k: row[k] for k in (
                "panel", "replicate", "artifact_path", "artifact_sha256",
                "artifact_bytes", "final_status")}
            for row in rows
        ],
    }
    for panel, suite_name, header, source_name in PANELS:
        suite = PROJECT / suite_name
        manifest["panels"].append({
            "panel": panel,
            "suite": suite_name,
            "header": header,
            "source": source_name,
            "seed_supported": panel in SEED_SUITES,
            "task_md5": {
                name: hashlib.md5((suite / "task" / name).read_bytes()).hexdigest()
                for name in ("SPEC.md", header, "test_visible.c")
            },
        })
    (BATCH / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False))

    summary: dict[str, dict[str, int]] = {}
    for row in rows:
        status = row["final_status"]
        bucket = summary.setdefault(row["panel"], {})
        bucket[status] = bucket.get(status, 0) + 1
    print("\nSUMMARY")
    for panel, _suite_name, _h, _s in PANELS:
        counts = summary.get(panel, {})
        print(f"{panel}: " + ", ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
