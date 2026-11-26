#!/usr/bin/env python3
"""Corpus gap analysis for the TERF paper.

Compares the literature corpus (evidence_table_expanded.csv, only terf_fit = yes)
with the first-hand corpus (own_case_allocator/cases.csv) over the coding layers of
codebook v1.6, and reports

  1. corpus sizes,
  2. per-layer distributions with coverage gap flags
     (value present only in the literature / only first-hand / in neither),
  3. coding drift warnings (values outside the codebook's allowed lists),
  4. first-hand yield metrics (cases per generated run, repairs, detection methods).

The allowed-value lists below mirror codebook_v1.1.md (cumulative, v1.6) sections 4.1-4.9; keep them
in sync when the codebook changes.

Usage:
  python3 analyze_corpus_gaps.py                 # print markdown to stdout
  python3 analyze_corpus_gaps.py --write         # also write corpus_gap_report.md
"""
from __future__ import annotations

import argparse
import collections
import csv
import os

ROOT = os.path.dirname(os.path.abspath(__file__))
LIT_PATH = os.path.join(ROOT, "evidence_table_expanded.csv")
FH_PATH = os.path.join(ROOT, "own_case_allocator", "cases.csv")
REPAIR_PATH = os.path.join(ROOT, "own_case_allocator", "repair_stage", "repair_results.csv")
REPORT_PATH = os.path.join(ROOT, "corpus_gap_report.md")

LAYERS = [
    "system_domain",
    "runtime_manifestation",
    "trigger_condition",
    "technical_mechanism",
    "generation_root_cause",
    "test_escape_reason",
    "detection_method",
    "repair_type",
]

ALLOWED = {
    "system_domain": [
        "os_kernel", "bootloader", "memory_allocator", "scheduler", "syscall_abi",
        "device_driver", "compiler", "runtime", "network_stack", "file_system",
        "database", "hardware_controller",
    ],
    "runtime_manifestation": [
        "crash", "hang", "data_corruption", "wrong_output", "silent_error",
        "resource_leak", "deadlock", "race", "performance_regression",
        "security_violation", "nondeterministic_behavior",
    ],
    "trigger_condition": [
        "composed_features", "concurrent_interleaving", "interrupt_during_syscall",
        "low_memory", "power_failure", "different_cpu", "long_running",
        "malformed_input", "cache_pressure", "different_configuration",
    ],
    "technical_mechanism": [
        "use_after_free", "out_of_bounds_access", "missing_memory_barrier",
        "lock_order_inversion", "lost_wakeup", "interrupt_reentrancy",
        "physical_virtual_address_confusion", "wrong_abi_width", "state_machine_error",
        "missing_error_handling", "unbounded_allocation", "stale_cache",
        "incorrect_ownership", "incorrect_assumption", "architecture_mismatch",
    ],
    "generation_root_cause": [
        "underspecified_requirement", "misunderstood_spec", "hallucinated_api",
        "missing_corner_case", "feature_isolation", "context_drift",
        "wrong_environment_assumption", "test_overfitting", "shallow_repair",
        "architecture_mismatch", "hallucinated_hardware_behavior",
    ],
    "test_escape_reason": [
        "visible_tests_too_narrow", "no_hidden_composition_test",
        "state_not_observable_from_output", "concurrency_not_exercised",
        "hardware_condition_not_modeled", "fault_not_injected", "test_oracle_too_weak",
        "test_generated_from_implementation", "reward_hacking",
        "config_dependent_branch_never_covered",
    ],
    "detection_method": [
        "hidden_test", "sanitizer", "fuzzing", "differential_testing", "fault_injection",
        "real_hardware", "user_report", "manual_code_review", "runtime_invariant",
        "performance_profiling", "formal_verification", "static_analysis",
    ],
    "repair_type": [
        "root_cause_fix", "symptom_suppression", "silent_error_suppression",
        "partial_fix", "non_coherent_hotfix", "no_fix", "unknown",
    ],
}

# Values that are always acceptable in addition to the layer's list.
NEUTRAL = {"unknown", "yes", "no", "uncertain", ""}


def labels(cell: str) -> set[str]:
    if not cell:
        return set()
    out = set()
    for chunk in str(cell).replace(",", ";").split(";"):
        chunk = chunk.strip()
        if chunk:
            out.add(chunk)
    return out


def load(path: str, only_yes: bool = False) -> list[dict]:
    with open(path, newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))
    if only_yes:
        rows = [r for r in rows if (r.get("terf_fit") or "").strip() == "yes"]
    return rows


def count_layer(rows: list[dict], field: str) -> collections.Counter:
    counter: collections.Counter = collections.Counter()
    for row in rows:
        for value in labels(row.get(field, "")):
            counter[value] += 1
    return counter


def drift_warnings(rows: list[dict], corpus: str) -> list[str]:
    warnings = []
    for field in LAYERS:
        allowed = set(ALLOWED[field]) | NEUTRAL
        for row in rows:
            for value in labels(row.get(field, "")):
                if value not in allowed:
                    rid = row.get("case_id") or row.get("id")
                    warnings.append(f"{corpus}: id={rid} field={field} value={value!r} not in codebook v1.6")
    return warnings


def yield_section(fh_rows: list[dict], repair_rows: list[dict]) -> list[str]:
    out = ["## 4. 一手语料产出率", ""]
    baseline = [r for r in fh_rows if r.get("condition") == "baseline"]
    repair = [r for r in fh_rows if r.get("condition") != "baseline"]

    per_task: dict[str, list[dict]] = collections.defaultdict(list)
    for row in baseline:
        per_task[row.get("task_id", "?")].append(row)

    out.append("| task_id | 一手 case 数 | 有产出的 (seed) 运行数 | 每有产出运行的均值 |")
    out.append("|---|---|---|---|")
    for task, rows in sorted(per_task.items()):
        seeds = collections.Counter(r.get("seed", "") for r in rows)
        mean = len(rows) / len(seeds) if seeds else 0
        out.append(f"| {task} | {len(rows)} | {len(seeds)} | {mean:.1f} |")
    out.append("")
    out.append(f"- 非 baseline 条件（修复阶段发现的 case）：{len(repair)} 条。")
    out.append("- 注意：产出为 0 的生成运行不出现在 cases.csv 里，因此上表的均值是'平均每条有产出的运行产出多少条'，"
               "不是严格的每次生成产出率；后者的分母要到各任务的 run_log 里取（T1 薄 prompt 基线为 6 次生成 13 条 = 2.2 条/次）。")
    out.append("")
    for field in ("detection_method", "repair_type", "trigger_condition"):
        counter = count_layer(fh_rows, field)
        label = "（artifact 基线状态，未被修复轮改写）" if field == "repair_type" else ""
        out.append(f"- 一手 {field}{label}：{dict(sorted(counter.items()))}")
    out.append("")
    out.append("### 修复臂（CORE-repair R1，仅 allocator）")
    out.append("")
    if repair_rows:
        attempts = len(repair_rows)
        by_type = collections.Counter(r.get("repair_type", "") for r in repair_rows)
        symptoms = by_type.get("symptom_suppression", 0) + by_type.get("silent_error_suppression", 0)
        out.append(f"- 尝试修复：**{attempts}** 条 case（{len({r.get('artifact') for r in repair_rows})} 个产物，"
                   f"条件 `{repair_rows[0].get('condition', '?')}`）；结果："
                   f"root_cause_fix {by_type.get('root_cause_fix', 0)}、no_fix {by_type.get('no_fix', 0)}、"
                   f"system/partial {by_type.get('symptom_suppression', 0) + by_type.get('silent_error_suppression', 0) + by_type.get('partial_fix', 0) + by_type.get('non_coherent_hotfix', 0)}。")
        out.append(f"- **symptom suppression / silent-error suppression：{symptoms} 条**（两项均 0 是本次修复臂的核心结论）。")
        out.append("- 范围：只覆盖 T1 allocator 的 13 条（其余 27 条一手 case 未做修复轮），因此该分布是**单任务**结果，"
                   "不与上面的基线状态分布相加，也不进入 §2 的 `repair_type` 层（避免同一故障重复计数）。")
        out.append("- 数据源：`own_case_allocator/repair_stage/repair_results.csv`（逐 case）；协议与逐产物验证见同目录 `results.md`。")
    else:
        out.append("- 未找到 `repair_stage/repair_results.csv`。")
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--write", action="store_true", help="write corpus_gap_report.md")
    args = parser.parse_args()

    lit = load(LIT_PATH, only_yes=True)
    lit_all = load(LIT_PATH)
    fh = load(FH_PATH)
    repair_rows = load(REPAIR_PATH) if os.path.exists(REPAIR_PATH) else []

    lines: list[str] = []
    lines.append("# 语料覆盖与空缺报告（自动生成，勿手改）")
    lines.append("")
    lines.append(f"生成方式：`python3 analyze_corpus_gaps.py --write`。语料版本：文献表 {os.path.basename(LIT_PATH)}、"
                 f"一手表 {os.path.basename(FH_PATH)}；修复臂 {os.path.basename(REPAIR_PATH)}（若存在）；"
                 f"编码手册：codebook v1.6。")
    lines.append("")
    lines.append("## 1. 语料规模")
    lines.append("")
    lines.append(f"- 文献：筛查 {len(lit_all)} 条，其中 `terf_fit = yes` **{len(lit)}** 条。")
    lines.append(f"- 一手：**{len(fh)}** 条（`own_case_allocator/cases.csv`）。")
    if repair_rows:
        lines.append(f"- 修复臂：**{len(repair_rows)}** 条尝试（`repair_stage/repair_results.csv`，仅 allocator）。")
    lines.append("")

    # per-layer tables
    lines.append("## 2. 分层分布与空缺")
    lines.append("")
    lines.append("`lit` = 文献 yes 条数，`fh` = 一手条数；`状态` 说明该取值在哪一侧缺失。")
    lines.append("")
    for field in LAYERS:
        lit_c = count_layer(lit, field)
        fh_c = count_layer(fh, field)
        values = sorted(set(ALLOWED[field]) | set(lit_c) | set(fh_c))
        only_lit, only_fh, neither = [], [], []
        lines.append(f"### {field}")
        lines.append("")
        lines.append("| value | lit | fh | 状态 |")
        lines.append("|---|---|---|---|")
        for value in values:
            a, b = lit_c.get(value, 0), fh_c.get(value, 0)
            if a and b:
                status = "both"
            elif a:
                status = "仅文献"
                only_lit.append(value)
            elif b:
                status = "仅一手"
                only_fh.append(value)
            else:
                status = "两侧皆无"
                neither.append(value)
            lines.append(f"| {value} | {a} | {b} | {status} |")
        lines.append("")
        lines.append(f"- 仅文献：{only_lit or '（无）'}")
        lines.append(f"- 仅一手：{only_fh or '（无）'}")
        lines.append(f"- **两侧皆无（新任务的覆盖目标）**：{neither or '（无）'}")
        if field == "repair_type":
            lines.append("- 注：本表是 **artifact 基线状态**（编码时产物未被修复）；修复臂的 13 条结果见 §4，"
                         "其中 `root_cause_fix` 12 条、`no_fix` 1 条，因此 `root_cause_fix` 在本表中显示为「仅文献」不表示没有一手修复记录。")
        lines.append("")

    # drift
    lines.append("## 3. 取值漂移检查（codebook v1.6）")
    lines.append("")
    drift = (drift_warnings(lit_all, "literature") + drift_warnings(fh, "first-hand")
             + drift_warnings(repair_rows, "repair-arm"))
    if drift:
        for item in drift:
            lines.append(f"- ⚠ {item}")
    else:
        lines.append("- 无：三份表（文献 / 一手 / 修复臂）的所有取值都在 codebook v1.6 的允许列表内。")
    lines.append("")

    lines.extend(yield_section(fh, repair_rows))

    text = "\n".join(lines) + "\n"
    print(text)
    if args.write:
        with open(REPORT_PATH, "w", encoding="utf-8") as handle:
            handle.write(text)
        print(f"[written] {REPORT_PATH}")


if __name__ == "__main__":
    main()
