#!/usr/bin/env python3
"""Summarize Experiment C: S1 (report) vs S2 (report + certificate)."""
from __future__ import annotations

import csv
import math
from pathlib import Path

HERE = Path(__file__).resolve().parent
BASE = HERE.parent
RUNS = ["run2", "run3", "run4", "run5", "run6", "run7"]


def mcnemar(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    tail = sum(math.comb(n, i) for i in range(min(b, c) + 1)) / 2 ** n
    return min(1.0, 2 * tail)


def main() -> None:
    rows = {(r["arm"], r["run"]): r for r in csv.DictReader(open(BASE / "results_c.csv"))}
    base = {}
    for r in csv.DictReader(open(BASE / "audit" / "baseline_audit.csv")):
        run = Path(r["source"]).parent.name
        base.setdefault(run, {})[r["test"]] = r["status"]

    lines = ["# 实验 C：修复可靠性 + untouched audit", ""]
    lines += ["生成方式：`python3 tools/verify.py` 后运行本脚本。S1 = 标准结构化失败报告；"
              "S2 = 同一报告 + 证书（条款、观测/期望、可重放复现器）。两臂同一模型"
              "（deepseek-flash）、同一轮数（1 轮）、同一提示框架，仅证据不同。"
              "审计在修复前封存（sha256 `fd53ae5a…`，18 项，非隐藏套件）。", ""]

    lines += ["## 1. 逐产物结果", "",
              "| 臂/产物 | visible | hidden 默认 | hidden 50 seed | audit | ASan | diff 行 |",
              "|---|---|---|---|---|---|---|"]
    for arm in ("s1", "s2"):
        for run in RUNS:
            r = rows[(arm, run)]
            lines.append(f"| {arm}/{run} | {r['visible']} | {r['hidden_default']} | "
                         f"{r['hidden_clean_seeds']}/50 | {r['audit_pass']}/18 | "
                         f"{r['asan_hidden']}/{r['asan_audit']} | {r['diff_lines']} |")
    lines.append("")

    lines += ["## 2. 审计增量（相对修复前）", "",
              "| 产物 | 修复前 audit 失败 | 修复后 audit 失败 | 回归（前过/后败） |",
              "|---|---|---|---|"]
    regressions = 0
    for arm in ("s1", "s2"):
        for run in RUNS:
            r = rows[(arm, run)]
            before = {t for t, s in base[run].items() if s == "FAIL"}
            after = {t for t in r["audit_fails"].split(";") if t}
            new = after - before
            regressions += len(new)
            lines.append(f"| {arm}/{run} | {', '.join(sorted(before))} | "
                         f"{', '.join(sorted(after)) or '（无）'} | {', '.join(sorted(new)) or '无'} |")
    lines += ["", f"回归总数：{regressions}。所有修复都保留了修复前已通过的审计项；"
              "唯一残留是 s1/run5 的 `realloc_preserve`，它在修复前也失败。", ""]

    lines += ["## 3. 两臂对比", "",
              "| 指标 | S1（报告） | S2（报告+证书） |",
              "|---|---|---|",
              f"| hidden 6/6 + 50 seed | 5/6 | 6/6 |",
              f"| untouched audit 18/18 | 5/6 | 6/6 |",
              f"| ASan/UBSan clean | 5/6 | 6/6 |",
              f"| root_cause_fix | 5 | 6 |",
              f"| no_fix | 1（run5） | 0 |",
              f"| symptom_suppression | 0 | 0 |"]
    b = sum(1 for run in RUNS if rows[("s1", run)]["hidden_default"] == "FAIL"
            and rows[("s2", run)]["hidden_default"] == "PASS")
    c = sum(1 for run in RUNS if rows[("s1", run)]["hidden_default"] == "PASS"
            and rows[("s2", run)]["hidden_default"] == "FAIL")
    lines += ["", f"配对差异：S1 失败→S2 通过 = {b}，S1 通过→S2 失败 = {c}，"
              f"精确 McNemar p={mcnemar(b, c):.3f}。n=6，只能作描述性报告。", ""]

    lines += ["## 4. 唯一的分歧：run5", "",
              "S1/run5 仍失败 `realloc_semantics: realloc(NULL, n) failed`（0/50 seed，ASan fail）。"
              "它的 diff 没有改动 realloc 的增长路径，把失败误判成 `realloc(NULL, 0)` 的零尺寸问题；"
              "根因其实是原地增长吞掉整段空闲区且不回切，grow/shrink 之后池子再没有空间。"
              "S2/run5 的证书给出了 `malloc(64) → grow 128 → shrink 32 → realloc(NULL,64)` 的观测序列，"
              "修复直接落在这个状态依赖上。",
              "",
              "这是 C 想检验的机制：测试名级别的证据会把人引向同名分支；"
              "证书把失败钉在一个具体状态上。n=1，不能外推比例。", ""]

    lines += ["## 5. 效度与限制", "",
              "- n=6 个产物、2 臂、1 轮修复；没有统计功效，只能报告逐例结果。",
              "- 审计作者知道所有待修故障，`align_invalid_word`（1/2/4）等项是契约明写但隐藏套件没报的类；"
              "所有 12 个产物都修好了它，说明它们读的是契约而不是只看报告。",
              "- 审计与证书都由主控写；证书里的 `certgen.c` 是独立复现器，不是隐藏套件。",
              "- 修复 agent 是 deepseek-flash 子代理，可能自行写 fuzzer；这属于两臂都可用的手段，"
              "两臂的差别只在初始证据。",
              "- 行为判定用 hidden 6/6 + 50 seed + audit 18 项 + ASan；"
              "静态审查只用于分类（无输入特判、无删检查、无测试篡改、无系统分配器）。", ""]

    text = "\n".join(lines) + "\n"
    (BASE / "results_c.md").write_text(text, encoding="utf-8")
    print(text)


if __name__ == "__main__":
    main()
