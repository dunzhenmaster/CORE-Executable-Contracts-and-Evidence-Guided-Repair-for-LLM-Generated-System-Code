#!/usr/bin/env python3
"""Experiment A: decompose the PCDS bundle into contract / detector / repair.

Reads rq6/results.csv (per-round gate records from the PCDS run) and derives the
2x2 cell means plus the paired contrasts that the PCDS headline (6/15 vs 15/15)
does not separate:

  factor 1  what the generator saw: thin prompt or full contract
  factor 2  which detector judged it: visible gate or CORE gate (hidden 6/6 +
            probes + ASan + 20 seeds)

Cells:
  (thin, visible)  15/15  by construction: every artifact was iterated until the
                          visible test passed, so this gate cannot discriminate.
  (thin, CORE)      6/15  PCDS baseline arm.
  (full, visible)  15/15  every CORE-arm artifact passed the visible gate.
  (full, CORE r0)   9/15  CORE arm before any repair round.
  (full, CORE fin) 15/15  after the repair loop.

Contrasts:
  detector effect   visible -> CORE, within each contract level
  contract effect   thin -> full, under the same CORE detector, at round 0
  repair effect     round 0 -> final, within the full-contract arm

Usage: python3 analyze_ablation.py [--write]
"""
from __future__ import annotations

import csv
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, "rq6", "results.csv")
OUT = os.path.join(HERE, "results_a.md")
TASKS = ["syscall", "kernel", "capability"]
RUNS = ["1", "2", "3", "4", "5"]


def load() -> tuple[dict, dict, dict, list]:
    rows = list(csv.DictReader(open(SRC, encoding="utf-8")))
    base = {(r["task"], r["run"]): r for r in rows if r["arm"] == "baseline"}
    r0 = {(r["task"], r["run"]): r for r in rows
          if r["arm"] == "core" and r["round"] == "0"}
    final = {}
    for r in rows:
        if r["arm"] != "core":
            continue
        k = (r["task"], r["run"])
        if k not in final or int(r["round"]) > int(final[k]["round"]):
            final[k] = r
    return base, r0, final, rows


def mcnemar(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    tail = sum(math.comb(n, i) for i in range(min(b, c) + 1)) / 2 ** n
    return min(1.0, 2 * tail)


def contrast(pairs: list[tuple[str, str]]) -> tuple[int, int, float]:
    b = sum(1 for x, y in pairs if x == "FAIL" and y == "PASS")
    c = sum(1 for x, y in pairs if x == "PASS" and y == "FAIL")
    return b, c, mcnemar(b, c)


def main() -> None:
    base, r0, final, rows = load()
    lines = ["# 实验 A：PCDS bundle 的三因子分解（由 rq6/results.csv 重算）", ""]
    lines += ["生成方式：`python3 analyze_ablation.py --write`。数据源：`rq6/results.csv`"
               "（每个 run 的每轮 gate 记录）。", ""]

    lines += ["## 1. 2×2 格子（外加修复前后）", "",
              "| 契约 / 判定器 | visible gate | CORE gate（round 0） | 普通判定器 | CORE gate（修复后） |",
              "|---|---|---|---|---|",
              "| 薄 prompt | 15/15（构造性） | **6/15** | — | — |",
              "| 完整契约 | 15/15 | **9/15** | **9/15†** | **15/15** |", "",
              "† T4 的普通判定器格子是配对测量的（同一 5 个新 round-0 产物：CORE 0/5，普通 0/5，"
              "见 `t4_cell.md`）；T3 在 CORE 下 5/5 按饱和处理；T6 只有 B 的 baseline 案例。"
              "所以 9/15 是合成值，不是 15 个产物都在普通判定器下测过。", ""]
    lines += ["`visible gate` 不能区分：每个产物都是迭代到可见测试通过才交的，"
               "所以两格都是 15/15 是生成流程的定义，不是结果。"
               "`CORE gate` = 隐藏套件 6/6 + 探针 + ASan/UBSan + 20 seed。", ""]

    pairs_contract = [(base[(t, n)]["final"], r0[(t, n)]["final"]) for t in TASKS for n in RUNS]
    b, c, p = contrast(pairs_contract)
    lines += ["## 2. 三个配对对比", "",
              "| 对比 | 变化的对数 | 变好 | 变坏 | 精确 McNemar p |",
              "|---|---|---|---|---|",
              f"| 契约：薄 → 完整（同一 CORE 判定器，round 0） | {len(pairs_contract)} | {b} | {c} | {p:.4f} |"]
    pairs_repair = [(r0[(t, n)]["final"], final[(t, n)]["final"]) for t in TASKS for n in RUNS]
    b2, c2, p2 = contrast(pairs_repair)
    lines += [f"| 修复：round 0 → 修复后（同一完整契约臂） | {len(pairs_repair)} | {b2} | {c2} | {p2:.4f} |"]
    pairs_pipeline = [(base[(t, n)]["final"], final[(t, n)]["final"]) for t in TASKS for n in RUNS]
    b3, c3, p3 = contrast(pairs_pipeline)
    lines += [f"| 流水线：baseline → CORE 最终（PCDS 头条） | {len(pairs_pipeline)} | {b3} | {c3} | {p3:.4f} |", ""]

    lines += ["## 3. 分任务（通过数 / 5）", "",
              "| task | 薄 + CORE | 完整 + CORE (r0) | 完整 + CORE (final) |",
              "|---|---|---|---|"]
    for t in TASKS:
        nb = sum(1 for n in RUNS if base[(t, n)]["final"] == "PASS")
        nr = sum(1 for n in RUNS if r0[(t, n)]["final"] == "PASS")
        nf = sum(1 for n in RUNS if final[(t, n)]["final"] == "PASS")
        lines += [f"| {t} | {nb}/5 | {nr}/5 | {nf}/5 |"]
    lines += ["", "读法：契约把故障从 syscall 赶到 kernel/capability；它没有减少故障总数"
              "（薄 9 个失败 → 完整 6 个失败，净 +3，p=0.45），真正把 6 个 round-0 失败清掉的是"
              "修复循环（6/6，p=0.031）。", ""]

    lines += ["## 4. 判定器各组件是否增加了判定（artifact 级）", "",
              "| 条件 | n | hidden 默认 | +20 seed | +探针 | +ASan |",
              "|---|---|---|---|---|---|"]
    for label, sel in [("薄，round 0", [r for r in rows if r["arm"] == "baseline"]),
                       ("完整，round 0", [r for r in rows if r["arm"] == "core" and r["round"] == "0"]),
                       ("完整，round 1", [r for r in rows if r["arm"] == "core" and r["round"] == "1"]),
                       ("完整，round 2", [r for r in rows if r["arm"] == "core" and r["round"] == "2"])]:
        a = sum(1 for r in sel if r["hidden"] == "PASS")
        b = sum(1 for r in sel if r["hidden"] == "PASS" and r["hidden_rng_clean"].endswith("/20")
                and r["hidden_rng_clean"].split("/")[0] == "20")
        c = sum(1 for r in sel if r["hidden"] == "PASS" and r["hidden_rng_clean"].split("/")[0] == "20"
                and r["probe_fail"] == "0")
        d = sum(1 for r in sel if r["hidden"] == "PASS" and r["hidden_rng_clean"].split("/")[0] == "20"
                and r["probe_fail"] == "0" and r["asan"] == "clean")
        lines += [f"| {label} | {len(sel)} | {a} | {b} | {c} | {d} |"]
    lines += ["", "读法：在这批产物上，hidden 默认套件通过 ⇒ 20 seed 全清 ⇒ 探针 0 失败 ⇒ ASan clean，"
              "三者没有改变任何一个 artifact 级的判定。所以 PCDS 不能拿探针/ASan/20 seed 去主张"
              "“多视角提高了检出”；它们的作用是**定位与置信**，不是判定产出。反过来说，"
              "CORE 的判定产出实际由 6 条隐藏测试承担，探针集的价值在证据（哪条义务、哪个状态）。", ""]

    lines += ["## 5. 这对论文意味着什么", "",
              "1. PCDS 的 headline（6/15 → 15/15）是**流水线**效应，不能拆成“契约有效”。"
              "round-0 的 9/15 说明完整契约单独只把通过数从 6 提到 9，且在 15 对上不显著。",
              "2. 契约的效果是**任务相关**的：syscall 0→5，kernel 1→0，capability 5→4。"
              "在并发交接任务上，更完整的契约没有消除故障，反而让 5/5 都在 round 0 失败。",
              "3. 修复循环是主要贡献：6 个 round-0 失败全部修好（2 个需要第二轮）。"
              "这把论文的主张从“契约 + 闸门”改成“契约把义务说清楚 + 闸门把失败变成可修的证据 + 修复循环收尾”。",
              "4. 缺失的格子（完整契约 + 普通判定器）已在 T4 上补齐：5 个新的 round-0 产物在 CORE 与"
              "一个从同一契约写出的普通模型驱动测试器下都是 0/5（`t4_cell.md`）。因此检测器不是收益来源；"
              "T3 饱和，T6 只有 B 的 baseline 案例。", ""]
    text = "\n".join(lines) + "\n"
    print(text)
    if "--write" in sys.argv:
        open(OUT, "w", encoding="utf-8").write(text)
        print(f"[written] {OUT}", file=sys.stderr)


if __name__ == "__main__":
    main()
