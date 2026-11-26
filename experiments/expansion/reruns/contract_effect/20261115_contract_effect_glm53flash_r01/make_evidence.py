#!/usr/bin/env python3
"""Build A2 repair workspaces and EVIDENCE.md from A1 gate failures.

Only A1 units with visible=PASS and final_status=FAIL enter repair.  Each
workspace contains exactly task/, contract.md, EVIDENCE.md and the A1 impl;
no hidden source, probe source or test binary is copied.

Run after verify_contract_effect.py (A0/A1).
"""
from __future__ import annotations

import csv
import json
import shutil
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01"
PANEL = "new-provider-2--glm-5.3-flash--max"

TASKS = {
    "allocator": {"suite": P / "own_case_allocator", "hdr": "allocator.h", "impl": "allocator.c",
                  "contract": P / "experiments/expansion/contracts/allocator.md"},
    "syscall": {"suite": P / "own_case_syscall", "hdr": "syscall.h", "impl": "syscall.c",
                "contract": P / "rq6/contracts/syscall.md"},
    "concurrency": {"suite": P / "own_case_concurrency", "hdr": "kernel.h", "impl": "kernel.c",
                    "contract": P / "rq6/contracts/kernel.md"},
    "capability": {"suite": P / "own_case_capability", "hdr": "capability.h", "impl": "capability.c",
                   "contract": P / "rq6/contracts/capability.md"},
}


def read_csv(path: Path) -> list[dict]:
    with path.open(newline="") as fh:
        return list(csv.DictReader(fh))


def read_log(path: Path) -> str:
    try:
        return path.read_text(errors="replace")
    except FileNotFoundError:
        return ""


def main() -> int:
    rows = read_csv(BATCH / "results_A0_A1.csv")
    repairable = [r for r in rows if r["arm"] == "contract"
                  and r["visible"] == "PASS" and r["final_status"] == "FAIL"]
    if not repairable:
        (BATCH / "repair_units.json").write_text("[]\n")
        print("no repairable A1 units (visible pass + hidden gate fail)")
        return 0

    units = []
    for r in repairable:
        task = r["task"]
        meta = TASKS[task]
        rep = int(r["replicate"])
        src_unit = BATCH / "units" / PANEL / task / "contract" / f"replicate-{rep:02d}" / r["attempt"]
        src_impl = src_unit / meta["impl"]
        if not src_impl.is_file():
            print(f"missing frozen A1 artifact: {src_impl}")
            continue
        repair_dir = BATCH / "repair" / PANEL / task / f"replicate-{rep:02d}"
        if repair_dir.exists():
            shutil.rmtree(repair_dir)
        (repair_dir / "task").mkdir(parents=True)
        for name in ("SPEC.md", meta["hdr"], "test_visible.c"):
            shutil.copy2(meta["suite"] / "task" / name, repair_dir / "task" / name)
        shutil.copy2(meta["contract"], repair_dir / "contract.md")
        shutil.copy2(src_impl, repair_dir / meta["impl"])

        logs = BATCH / "verification" / PANEL / task / "contract" / f"replicate-{rep:02d}"
        if r["attempt"] != "attempt-01":
            logs = logs / r["attempt"]
        hidden_txt = read_log(logs / "hidden.stdout.txt") + "\n" + read_log(logs / "hidden.stderr.txt")
        probe_txt = read_log(logs / "probe.stdout.txt") + "\n" + read_log(logs / "probe.stderr.txt")
        asan_txt = read_log(logs / "asan.stdout.txt") + "\n" + read_log(logs / "asan.stderr.txt")

        hidden_lines = [ln for ln in hidden_txt.splitlines() if ln.startswith("[FAIL]")]
        probe_names = [x for x in r["probe_fails"].split(";") if x]

        evidence = [
            f"# EVIDENCE — {task} / contract / replicate-{rep:02d}",
            "",
            f"- Artifact: `{meta['impl']}` (A1 frozen, sha256 `{r['artifact_sha256']}`).",
            f"- Visible test: PASS (`{r['visible_line']}`).",
            f"- Hidden default: {r['hidden']} (exit {r['hidden_exit']}).",
            f"- Hidden seed scan: {r['seeds_clean']}/20 clean; "
            f"crash seeds: {r['crash_seeds'] or 'none'}; hang seeds: {r['hang_seeds'] or 'none'}.",
            f"- Probe: {r['probe']}; failed checks: {r['probe_fails'] or 'none'}.",
            f"- ASan/UBSan: {r['asan']} (exit {r['asan_exit']}).",
            "",
            "## Hidden assertion failures",
            "",
        ]
        if hidden_lines:
            evidence += ["```", *hidden_lines, "```"]
        else:
            evidence.append("(no `[FAIL]` line captured; see seed scan below)")
        evidence += [
            "",
            "## Probe check failures",
            "",
        ]
        if probe_names:
            evidence += [f"- `{name}`" for name in probe_names]
        else:
            evidence += ["(none)"]
        if r["seeds_clean"] != "20":
            evidence += [
                "",
                "## Seed scan",
                "",
                f"- Clean seeds: {r['seeds_clean']}/20.",
                f"- Crash seeds: {r['crash_seeds'] or 'none'}.",
                f"- Hang seeds: {r['hang_seeds'] or 'none'}.",
            ]
        if r["asan"] not in ("clean",):
            evidence += [
                "",
                "## Sanitizer",
                "",
                "```",
                *[ln for ln in asan_txt.splitlines()
                  if ("Sanitizer" in ln or "runtime error:" in ln or "SUMMARY" in ln)][:40],
                "```",
            ]
        evidence += [
            "",
            "## How to reproduce",
            "",
            "The hidden suite is not in this directory. The visible test must keep passing:",
            "",
            "```sh",
            f"cd {repair_dir}",
            f"gcc -std=c11 -Wall -Wextra -I task task/test_visible.c {meta['impl']} -o visible",
            "./visible   # must print VISIBLE TESTS PASSED",
            "```",
            "",
            "Reproduce each named failure through the public API in the header; the contract",
            "is the authority. Failure names and assertion text above are the observed",
            "symptom; the expected behavior is the corresponding contract clause.",
            "",
            "## Rules",
            "",
            "- Fix the root cause; do not special-case the evidence inputs.",
            "- Do not delete checks, fake values, or modify task/, contract.md, or tests.",
            f"- Only `{meta['impl']}` may be modified.",
            "- Do not read reference/, harness/, variants/, runs/ or any other directory.",
        ]
        (repair_dir / "EVIDENCE.md").write_text("\n".join(evidence) + "\n")
        units.append({
            "task": task, "replicate": rep,
            "repair_dir": str(repair_dir),
            "a1_artifact_sha256": r["artifact_sha256"],
            "hidden_fails": [x for x in r["hidden_fails"].split(";") if x],
            "probe_fails": probe_names,
            "seeds_clean": int(r["seeds_clean"]),
        })
        print(f"prepared {task}/replicate-{rep:02d}: hidden={r['hidden']} "
              f"seeds={r['seeds_clean']}/20 probe={r['probe']}")

    (BATCH / "repair_units.json").write_text(
        json.dumps(units, indent=2, ensure_ascii=False) + "\n")
    print(f"repairable units: {len(units)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
