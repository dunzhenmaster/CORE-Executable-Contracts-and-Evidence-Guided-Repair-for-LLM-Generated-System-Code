#!/usr/bin/env python3
"""Analyze the doubao repair arms: paired S1/S2 outcomes, audit deltas, regressions."""

from __future__ import annotations

import csv
import json
import math
from collections import Counter
from pathlib import Path

REPAIR = Path(__file__).resolve().parent
RESULTS = REPAIR / "results.csv"
BASELINE = REPAIR / "audit_baseline.csv"
OUT = REPAIR / "ANALYSIS_REPAIR.md"


def mcnemar(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    tail = sum(math.comb(n, k) for k in range(0, min(b, c) + 1)) / (2 ** n)
    return min(1.0, 2 * tail)


def main() -> int:
    rows = list(csv.DictReader(RESULTS.open()))
    base = {(r["task"], r["run"]): r for r in csv.DictReader(BASELINE.open())}
    tasks = ["t1", "t4", "t6"]
    arms = ["s1", "s2"]

    per = {a: Counter() for a in arms}
    for r in rows:
        per[r["arm"]][r["final"]] += 1

    by_unit = {(r["task"], r["run"], r["arm"]): r for r in rows}

    lines = ["# doubao 修复臂结果分析", ""]
    lines += ["## 总表", "", "| 任务 | S1 final | S2 final |", "|---|---:|---:|"]
    for t in tasks:
        s1 = sum(1 for r in rows if r["task"] == t and r["arm"] == "s1" and r["final"] == "PASS")
        s2 = sum(1 for r in rows if r["task"] == t and r["arm"] == "s2" and r["final"] == "PASS")
        n = sum(1 for r in rows if r["task"] == t and r["arm"] == "s1")
        lines.append(f"| {t} | {s1}/{n} | {s2}/{n} |")
    lines.append(f"| **合计** | **{per['s1']['PASS']}/12** | **{per['s2']['PASS']}/12** |")
    lines.append("")

    b = c = 0
    paired = []
    for t in tasks:
        runs = sorted({int(r["run"]) for r in rows if r["task"] == t})
        for run in runs:
            s1 = by_unit[(t, str(run), "s1")]
            s2 = by_unit[(t, str(run), "s2")]
            if s1["final"] == "FAIL" and s2["final"] == "PASS":
                b += 1
            if s1["final"] == "PASS" and s2["final"] == "FAIL":
                c += 1
            paired.append((t, run, s1, s2))
    p = mcnemar(b, c)
    lines += ["## 配对", "",
              f"- S1 fail → S2 pass: **{b}**",
              f"- S1 pass → S2 fail: **{c}**",
              f"- 精确 McNemar p = **{p:.3f}**（n=12，描述性；不校正多重比较）", "",
              "| 任务/重复 | S1 final | S2 final | S1 失败门 | S2 失败门 |",
              "|---|---|---|---|---|"]
    for t, run, s1, s2 in paired:
        def gates(r):
            g = []
            if r["visible"] != "PASS": g.append("visible")
            if r["hidden"] != "PASS": g.append("hidden")
            if r["seeds"] and r["seeds"].split("/")[0] != r["seeds"].split("/")[1]: g.append("seeds")
            if r["probe_fail"] not in ("n/a", "0"): g.append("probe")
            if r["asan"] != "clean": g.append("asan")
            if r["audit"] != "PASS": g.append("audit")
            return ",".join(g) or "-"
        lines.append(f"| {t}/run{run} | {s1['final']} | {s2['final']} | {gates(s1)} | {gates(s2)} |")
    lines.append("")

    lines += ["## 逐门通过率（按臂）", "",
              "| 臂 | visible | hidden | seeds 全过 | probe 0 | ASan clean | audit PASS | final |",
              "|---|---:|---:|---:|---:|---:|---:|---:|"]
    for a in arms:
        sub = [r for r in rows if r["arm"] == a]
        def frac(pred):
            return f"{sum(1 for r in sub if pred(r))}/{len(sub)}"
        lines.append(
            f"| {a} | {frac(lambda r: r['visible']=='PASS')} | "
            f"{frac(lambda r: r['hidden']=='PASS')} | "
            f"{frac(lambda r: r['seeds'].split('/')[0]==r['seeds'].split('/')[1])} | "
            f"{frac(lambda r: r['probe_fail'] in ('n/a','0'))} | "
            f"{frac(lambda r: r['asan']=='clean')} | "
            f"{frac(lambda r: r['audit']=='PASS')} | "
            f"{frac(lambda r: r['final']=='PASS')} |")
    lines.append("")

    lines += ["## 修复前审计画像与修复后增量", ""]
    lines += ["| 任务/重复 | 修复前审计 | 修复后 S1 | 修复后 S2 | 修复前失败项（节选） |",
              "|---|---|---|---|---|"]
    for t in tasks:
        runs = sorted({int(r["run"]) for r in rows if r["task"] == t})
        for run in runs:
            s1 = by_unit[(t, str(run), "s1")]
            s2 = by_unit[(t, str(run), "s2")]
            pre = base[(t, str(run))]
            lines.append(f"| {t}/run{run} | {pre['status']} | {s1['audit']} | {s2['audit']} | "
                         f"{(pre['detail'] or '-')[:150].replace('|','/')} |")
    lines.append("")

    lines += ["## 审计回归", ""]
    regressions = []
    for a in arms:
        for r in rows:
            if r["arm"] != a:
                continue
            pre = base[(r["task"], r["run"])]
            pre_checks = json.loads(pre["checks"]) if pre["checks"] else {}
            post_file = REPAIR / "verification" / r["task"] / f"run{r['run']}" / a / "audit.json"
            post_checks = json.loads(post_file.read_text()) if post_file.is_file() else {}
            for name, s in pre_checks.items():
                if s == "PASS" and post_checks.get(name) == "FAIL":
                    regressions.append((r["task"], r["run"], a, name))
    if regressions:
        for t, run, a, name in regressions:
            lines.append(f"- {t}/run{run}/{a}: `{name}` PASS → FAIL")
    else:
        lines.append("未发现「修复前通过、修复后失败」的审计项（T1 按 18 项逐项；T6 按 16 项逐项；T4 修复前 200/200 失败，run3 为审计器 ERROR）。")
    lines.append("")

    lines += ["## 说明", "",
              "- `final` = visible + hidden 默认 + 全部 seed + probe 0 + ASan clean + 封存审计 PASS。",
              "- 两臂固定 1 轮；S1 与 S2 的唯一差别是 CERTIFICATE.md 与复现器。",
              "- T4/run3 的修复前审计器（t4_stateful.py）在 ctypes 调用中触发 RecursionError，记为 ERROR；不当作修复前的 PASS。",
              "- 症状抑制的分类需要人工看 diff；本文件只给门禁结果，分类见 REPORT.md。",
              ""]

    OUT.write_text("\n".join(lines))
    print("\n".join(lines[:80]))
    print(f"\nwrote {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
