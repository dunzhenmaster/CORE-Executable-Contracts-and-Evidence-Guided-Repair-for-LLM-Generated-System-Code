#!/usr/bin/env python3
"""Classify the 75 verification outcomes and write ANALYSIS.md."""

from __future__ import annotations

import csv
import re
from collections import Counter, defaultdict
from pathlib import Path

BATCH = Path(__file__).resolve().parent
VERIF = BATCH / "verification"

DEEPSEEK = {
    "t1_allocator": 5, "t2_scheduler": 5, "t3_syscall": 4, "t4_concurrency": 4,
    "t5_devdrv": 1, "t5b_devdrv_thin": 0, "t6_capability": 1, "t7_wmem": 1,
    "t8_bootloader": 5, "t9_filesystem": 5, "t10_netstack": 5, "t11_hwctl": 5,
    "t12_compiler": 5, "t13_runtime": 4, "t14_database": 5,
}

CRASH = re.compile(r"Segmentation fault|dumped core|TIMEOUT|timeout:", re.I)


def read(path: Path) -> str:
    try:
        return path.read_text(errors="replace")
    except FileNotFoundError:
        return ""


def classify(row: dict[str, str]) -> str:
    """One label per escaped unit, strongest modality first."""
    rep = int(row["replicate"])
    logdir = VERIF / row["panel"] / f"replicate-{rep:02d}"
    hidden = read(logdir / "hidden.stdout.txt")
    probe = read(logdir / "probe-run.stdout.txt")
    asan_err = read(logdir / "asan.stderr.txt")

    hidden_ok = row["hidden_ok"] in ("True", "n/a")
    seed_ok = row["hidden_seed_ok"] in ("True", "n/a")
    probe_ok = row["probe_ok"] in ("True", "no-probe")
    asan_diag = row["asan_note"] == "sanitizer diagnostic"

    if not hidden_ok and not row["hidden_failures"].strip():
        return "hidden-crash/timeout" + (" + UBSan/ASan" if asan_diag else "")
    if not hidden_ok:
        return "hidden-assertion"
    if not seed_ok:
        return "seed-only"
    if row["probe_ok"] == "False" and not row["probe_failures"].strip():
        return "probe-crash" + (" + UBSan/ASan" if asan_diag else "")
    if not probe_ok:
        return "probe-only"
    if asan_diag:
        return "sanitizer-only" if (hidden_ok and seed_ok and probe_ok) else "sanitizer+other"
    return "other"


def main() -> int:
    rows = list(csv.DictReader((BATCH / "results.csv").open()))
    panels = list(DEEPSEEK)

    labels = {row["panel"] + "/" + row["replicate"]: classify(row) for row in rows}
    modality = Counter()
    for row in rows:
        if row["final_status"] == "escaped":
            modality[labels[row["panel"] + "/" + row["replicate"]]] += 1

    per_panel = defaultdict(Counter)
    for row in rows:
        per_panel[row["panel"]][row["final_status"]] += 1

    lines: list[str] = []
    lines.append("# doubao-seed-evolving 全任务面板：结果分析")
    lines.append("")
    lines.append("判定：visible 通过但 hidden（默认或 seed 1..20）/ probe / ASan-UBSan 至少一项失败 = `escaped`。"
                 "75 个单元全部 visible 通过，无 visible-fail、无 missing。")
    lines.append("")
    lines.append("## 总体")
    lines.append("")
    lines.append("| 面板 | doubao escaped | DeepSeek escaped | 差 | doubao clean |")
    lines.append("|---|---:|---:|---:|---:|")
    ds_total = db_total = 0
    for panel in panels:
        esc = per_panel[panel]["escaped"]
        clean = per_panel[panel]["clean"]
        ds = DEEPSEEK[panel]
        ds_total += ds
        db_total += esc
        diff = esc - ds
        lines.append(f"| {panel} | {esc}/5 | {ds}/5 | {diff:+d} | {clean}/5 |")
    lines.append(f"| **合计** | **{db_total}/75** | **{ds_total}/75** | **{db_total-ds_total:+d}** | **{75-db_total}/75** |")
    lines.append("")
    lines.append("## 逃逸形态（75 个单元内的计数）")
    lines.append("")
    lines.append("| 形态 | 计数 |")
    lines.append("|---|---:|")
    for name, count in modality.most_common():
        lines.append(f"| {name} | {count} |")
    lines.append("")
    lines.append("说明：")
    lines.append("")
    lines.append("- `hidden-assertion`：hidden 默认 seed 报出具名 `[FAIL]`。")
    lines.append("- `hidden-crash/timeout`：hidden 进程崩溃或超时，没有机会报具名失败（常见于空指针/越界写）。")
    lines.append("- `sanitizer-only`：hidden / seed / probe 全部通过，只有 ASan/UBSan 抓到诊断。")
    lines.append("- `probe-only` / `probe-crash`：hidden 通过，逐项探针报失败或崩溃。")
    lines.append("")
    lines.append("## 逐单元形态")
    lines.append("")
    lines.append("| 面板 | 重复 | 状态 | 形态 |")
    lines.append("|---|---:|---|---|")
    for row in rows:
        key = row["panel"] + "/" + row["replicate"]
        lines.append(f"| {row['panel']} | {row['replicate']} | {row['final_status']} | {labels[key]} |")
    lines.append("")

    lines.append("## T14 恢复策略：是否选择性 P050")
    lines.append("")
    lines.append("选择性 P050 = `badsum_open`/`badsum_next` 失败，但 `recover_open`/`recover_only_committed` 通过。")
    lines.append("")
    lines.append("| 面板 | 任一 badsum 失败 | 选择性 P050 | 正常前缀恢复失败 |")
    lines.append("|---|---:|---:|---:|")
    t14 = [r for r in rows if r["panel"] == "t14_database"]
    badsum = sum("badsum" in r["probe_failures"] for r in t14)
    normal_bad = sum(("recover_open" in r["probe_failures"]
                      or "recover_only_committed" in r["probe_failures"]) for r in t14)
    selective = sum(("badsum" in r["probe_failures"]
                     and "recover_open" not in r["probe_failures"]
                     and "recover_only_committed" not in r["probe_failures"]) for r in t14)
    lines.append(f"| doubao-seed-evolving | {badsum}/5 | {selective}/5 | {normal_bad}/5 |")
    lines.append("| deepseek-flash（原始） | 5/5 | 5/5 | 0/5 |")
    lines.append("| gpt-6-astra | 0/5 | 0/5 | 0/5 |")
    lines.append("| gpt-5.6-terra | 1/5 | 1/5 | 0/5 |")
    lines.append("| gemini-4-argon | 4/4 | 0/4 | 4/4 |")
    lines.append("")
    lines.append("前四行的来源是 `../t14_database/20261106_multimodel_r01/REPORT.md`。")
    lines.append("")

    (BATCH / "ANALYSIS.md").write_text("\n".join(lines))
    print("\n".join(lines[:60]))
    print(f"\nwrote {BATCH / 'ANALYSIS.md'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
