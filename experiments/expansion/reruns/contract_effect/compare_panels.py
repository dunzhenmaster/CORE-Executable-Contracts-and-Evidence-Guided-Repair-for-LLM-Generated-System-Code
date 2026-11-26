#!/usr/bin/env python3
"""Cross-model comparison of the contract-effect experiment.

Six panels share the same 4 tasks, arms, contracts and harnesses:
  GLM 5.3 flash, Kimi K2.8 preview, doubao-seed-evolving,
  gpt-6.1-sol (single-model panel since 2026-11-17), MiniMax-M3.1-Flash, Qwen4-Max.

Every number is read from each batch's own frozen results table (not re-verified
here); harness identity was checked separately against the repo files.  Reports
per-task and per-arm gate pass counts, Fisher tests for A0 vs A1, and flags the
differences in isolation tier / A2 coverage that make some columns non-comparable.
"""
from __future__ import annotations

import csv
import json
import math
from collections import Counter
from pathlib import Path

import numpy as np
from scipy.stats import binomtest, fisher_exact

CE = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect")
TASKS = [("T1", "allocator"), ("T3", "syscall"), ("T4", "concurrency"), ("T6", "capability")]

BATCHES = {
    "GLM 5.3 flash": {"dir": "20261115_contract_effect_glm53flash_r01",
                      "table": "results.csv", "isolation": "workflow (tool-enforced)",
                      "note": "GLM batch"},
    "Kimi K2.8 preview": {"dir": "20261115_contract_effect_kimi_r01",
                          "table": "results.csv", "isolation": "workflow",
                          "note": "Kimi batch"},
    "doubao-seed-evolving": {"dir": "20261115_contract_effect_r01",
                             "table": "results.csv", "isolation": "workflow",
                             "note": "doubao batch; A2 empty (A1 20/20)"},
    "gpt-6.1-sol": {"dir": "20261116_contract_effect_gpt61sol_r01",
                    "table": "results.csv", "isolation": "workflow",
                    "note": "40/40 sol$enabled; 3 former astra-reused cells replaced 2026-11-17 (DEVIATIONS D8); A2 empty"},
    "MiniMax-M3.1-Flash": {"dir": "20261116_contract_effect_mm_r01",
                           "table": "results_generation.csv", "repair_table": "results_repair.csv",
                           "isolation": "weak (prompt-only)",
                           "note": "A2: 3 fixed, 1 no_fix"},
    "Qwen4-Max": {"dir": "20261116_contract_effect_qwen4_r01",
                  "table": "results.csv", "isolation": "weak (prompt-only)",
                  "note": "A2: 6 units"},

}


# DeepSeek models ran the same four tasks in the earlier 2026-10-30 expansion
# matrix (7 tasks x 2 arms; CORE = contract, CORE final = contract + repair).
# Only the four overlapping tasks are used here.  Counts are taken from
# experiments/expansion/MATRIX.md and cross-checked against the archived
# results_v4pro_*.csv / results_flash_C.csv / rq6/results.csv.
LEGACY = {
    "DeepSeek V4 Pro (expansion 2026-10-30)": {
        "dir": "experiments/expansion", "source": "MATRIX.md + results_v4pro_A/B.csv",
        "isolation": "workflow (CreateWorkflow subagents)",
        "counts": {
            "T1": {"A0": (0, 5), "A1": (5, 5), "A2": (5, 5)},
            "T3": {"A0": (0, 5), "A1": (4, 5), "A2": (5, 5)},
            "T4": {"A0": (0, 5), "A1": (4, 5), "A2": (5, 5)},
            "T6": {"A0": (2, 5), "A1": (4, 5), "A2": (5, 5)},
        },
        "repair_units": 3,
        "caveat": "earlier batch; CORE final allowed up to 2 repair rounds",
    },
    "DeepSeek Flash (RQ6 + expansion 2026-10-17/30)": {
        "dir": "rq6 + experiments/expansion", "source": "MATRIX.md + rq6/results.csv + results_flash_C.csv",
        "isolation": "workflow",
        "counts": {
            "T1": {"A0": (0, 5), "A1": (3, 5), "A2": (5, 5)},
            "T3": {"A0": (0, 5), "A1": (5, 5), "A2": (5, 5)},
            "T4": {"A0": (1, 5), "A1": (0, 5), "A2": (5, 5)},
            "T6": {"A0": (5, 5), "A1": (4, 5), "A2": (5, 5)},
        },
        "repair_units": 8,
        "caveat": "T3/T4/T6 from rq6 archive, T1 from expansion stage 3",
    },
}


def task_of(row: dict) -> str | None:
    """Normalise task id to T1/T3/T4/T6."""
    raw = (row.get("task") or row.get("suite") or "").strip()
    mapping = {"T1": "T1", "allocator": "T1", "T3": "T3", "syscall": "T3",
               "T4": "T4", "concurrency": "T4", "T6": "T6", "capability": "T6"}
    return mapping.get(raw, raw if raw in ("T1", "T3", "T4", "T6") else None)


def arm_of(row: dict) -> str:
    a = (row.get("arm") or "").strip()
    return {"baseline": "A0", "contract": "A1", "contract+repair": "A2",
            "A0": "A0", "A1": "A1", "A2": "A2"}.get(a, a)


def final_of(row: dict) -> str:
    f = (row.get("final") or row.get("final_status") or row.get("status") or "").strip()
    return f.upper()


def load_batch(cfg: dict):
    """Return {(task, arm): {replicate: bool_pass}} plus extra stats."""
    d = CE / cfg["dir"]
    table = cfg["table"]
    rows = []
    if table:
        with (d / table).open(newline="") as fh:
            rows = list(csv.DictReader(fh))
    cells = {}
    for r in rows:
        t, a = task_of(r), arm_of(r)
        if not t or a not in ("A0", "A1", "A2"):
            continue
        rep = r.get("replicate") or r.get("rep")
        if rep is None:
            continue
        cells.setdefault((t, a), {})[int(rep)] = final_of(r) == "PASS"

    if cfg.get("repair_table"):
        with (d / cfg["repair_table"]).open(newline="") as fh:
            for r in csv.DictReader(fh):
                t = task_of(r)
                if not t:
                    continue
                rep = r.get("replicate") or r.get("rep")
                if rep is None:
                    continue
                cells.setdefault((t, "A2"), {})[int(rep)] = final_of(r) == "PASS"
        rows = rows + list(csv.DictReader((d / cfg["repair_table"]).open(newline="")))
    return rows, cells


def finalize_a2(cells: dict, tasks) -> dict:
    """A2 final state = A1 PASS units preserved + A2 rows override failures.

    Panels store A2 in two ways: full 20 rows (GLM/Kimi/gpt-6.1-sol) or repair-only
    (MiniMax/Qwen).  Unioning on replicate gives the same final state either way.
    """
    out = {}
    for t, _ in tasks:
        a1 = cells.get((t, "A1"), {})
        a2 = cells.get((t, "A2"), {})
        if not isinstance(a1, dict) or "count" in a1:
            out[(t, "A2")] = a2
            continue
        reps = set(a1) | set(a2)
        merged = {}
        for rep in reps:
            if rep in a2:
                merged[rep] = a2[rep]
            elif rep in a1 and a1[rep] is True:
                merged[rep] = True          # A1 passed; not sent to repair
            # A1 failed and no A2 row -> not repaired (should not happen)
        out[(t, "A2")] = merged
    return out


def count_cell(entry) -> tuple[int, int]:
    if isinstance(entry, dict) and "count" in entry:
        return entry["count"], entry["n"]
    return sum(1 for v in entry.values() if v), len(entry)


def wilson(k, n, z=1.959963984540054):
    if n == 0:
        return (0.0, 0.0)
    p = k / n
    denom = 1 + z * z / n
    c = (p + z * z / (2 * n)) / denom
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / denom
    return max(0.0, c - h), min(1.0, c + h)


def main():
    data = {}
    for name, cfg in BATCHES.items():
        rows, cells = load_batch(cfg)
        cells.update(finalize_a2(cells, TASKS))
        data[name] = {"cells": cells, "rows": rows, "cfg": cfg}

    for name, spec in LEGACY.items():
        cells = {}
        for t, arms in spec["counts"].items():
            for a, (k, n) in arms.items():
                cells[(t, a)] = {"count": k, "n": n}
        data[name] = {"cells": cells, "rows": [],
                      "cfg": {"dir": spec["dir"], "table": spec["source"],
                              "isolation": spec["isolation"], "note": spec["caveat"]},
                      "repair_units": spec["repair_units"]}

    lines = ["# 契约实验跨模型对比（T1/T3/T4/T6，A0 baseline vs A1 contract）", ""]
    lines += [
        "共 **8 个面板**：6 个 2026-11-15/16 的 `contract_effect` 批次 + 2 个 DeepSeek 早期",
        "expansion 面板（v4-pro、flash）。六套新批次共用同一套任务三件套、逐字契约、隐藏套件与",
        "gate，已逐文件核对：`harness` 哈希与仓库当前文件**全部一致**；契约哈希同为",
        "T1 `510795ab…`、T3 `1b2adc97…`、T4 `456d5cd4…`、T6 `2e9c8c12…`。",
        "",
        "> 注意：本表是**描述性跨批次对比**。批次日期、provider、推理档位与隔离层级不同，",
        "> 不能把差异归因于单一因素。MiniMax/Qwen 的隔离是 weak（仅提示词约束、同机 root），",
        "> 其数字应打折解读；其余为 workflow 生成（`CreateWorkflow` 子代理，隔离目录）。",
        "",
        "## 0. DeepSeek 说明（为什么单独标为 legacy）",
        "",
        "DeepSeek **跑过这四个任务**，但不在 2026-11-15/16 的 `contract_effect` 批次里，而在",
        "更早的 **2026-10-30 expansion 矩阵**（7 任务 × 2 臂 × 5 上下文）和 **2026-10-17 RQ6**",
        "归档中。本表把两个 DeepSeek 模型按同四任务子集并入，臂映射为：",
        "",
        "| expansion 术语 | 本表臂 | 说明 |",
        "|---|---|---|",
        "| baseline | A0 | 薄提示词，3 件套 |",
        "| CORE round 0 | A1 | 加 contract.md，未修复 |",
        "| CORE final | A2 | round 0 + 修复（**最多 2 轮**） |",
        "",
        "来源与差异：v4-pro 取 `results_v4pro_A/B.csv` 与 `MATRIX.md`；flash 的 T3/T4/T6 来自",
        "RQ6 归档、T1 来自 expansion 阶段 3。契约文件与当前完全同哈希；旧批次没有记录逐文件",
        "harness 哈希，只能按“同一仓库 harness 文件”推断一致。**A2 允许 2 轮修复**，与本批",
        "新面板的一轮 A2 不同，故 DeepSeek 只作 legacy 参考，并入主表但不与一轮 A2 直接比。",
        "",
        "## 1. 逐面板 × 任务通过数（gate = visible+hidden+20 seeds+probe+ASan）",
        "",
        "| 面板 | 臂 | T1 allocator | T3 syscall | T4 concurrency | T6 capability | 合计 |",
        "|---|---|---|---|---|---|---|",
    ]
    totals = {}
    for name, d in data.items():
        cells = d["cells"]
        for arm in ("A0", "A1", "A2"):
            cols = []
            tk = tn = 0
            for t, _slug in TASKS:
                k, n = count_cell(cells.get((t, arm), {}))
                cols.append(f"{k}/{n}" if n else "—")
                tk += k
                tn += n
            lines.append(f"| {name} | {arm} | " + " | ".join(cols) + f" | {tk}/{tn} |")
            totals[(name, arm)] = (tk, tn)
    lines += ["", "## 2. 契约单独效应（A0 → A1，逐任务 Fisher 精确，非配对）", "",
              "| 面板 | T1 p | T3 p | T4 p | T6 p | 合计 A0→A1 | 合计 Fisher p |",
              "|---|---|---|---|---|---|---|"]
    summary = {}
    for name, d in data.items():
        cells = d["cells"]
        ps = []
        for t, _ in TASKS:
            k0, n0 = count_cell(cells.get((t, "A0"), {}))
            k1, n1 = count_cell(cells.get((t, "A1"), {}))
            p = float(fisher_exact([[k1, n1 - k1], [k0, n0 - k0]], alternative="two-sided")[1])
            ps.append(p)
        a0 = totals[(name, "A0")]
        a1 = totals[(name, "A1")]
        pooled_p = float(fisher_exact([[a1[0], a1[1] - a1[0]], [a0[0], a0[1] - a0[0]]],
                                     alternative="two-sided")[1])
        lines.append(f"| {name} | " + " | ".join(f"{p:.4g}" for p in ps)
                     + f" | {a0[0]}→{a1[0]} (n={a0[1]}) | {pooled_p:.4g} |")
        summary[name] = {"per_task_p": dict(zip([t for t, _ in TASKS], ps)),
                         "A0": a0, "A1": a1, "pooled_p": pooled_p}

    lines += ["", "## 3. 跨面板汇总（描述性）", "",
              "| 面板 | A0 baseline | A1 contract | 增量 | A2 contract+repair | A2 修复单元 | 隔离 |",
              "|---|---|---|---|---|---|---|"]
    for name, d in data.items():
        a0 = totals[(name, "A0")]
        a1 = totals[(name, "A1")]
        a2 = totals[(name, "A2")]
        if "repair_units" in d:
            repaired = d["repair_units"]
        else:
            rp = CE / d["cfg"]["dir"] / "repair_units.json"
            repaired = len(json.loads(rp.read_text())) if rp.exists() else 0
        a2_txt = f"{a2[0]}/{a2[1]}" if a2[1] else "—（A1 全过，无修复单元）"
        lines.append(f"| {name} | {a0[0]}/{a0[1]} ({a0[0]/a0[1]:.0%}) | "
                     f"{a1[0]}/{a1[1]} ({a1[0]/a1[1]:.0%}) | "
                     f"{a1[0]-a0[0]:+d} | {a2_txt} | "
                     f"{repaired} | {d['cfg']['isolation']} |")

    lines += ["", "## 4. 读法", "",
              "- **A1 在 4/6 个新批次达到 17–20/20**（doubao/gpt-6.1-sol 20/20、GLM 17/20、MiniMax 16/20）；",
              "  Kimi 只有 10/20、Qwen 14/20。契约不是“万能”：Kimi 的 T4 1/5、Qwen 的 T1 2/5 与 T4 2/5",
              "  说明契约臂本身仍可能大量失败，尤其当模型较弱或不按契约实现时。",
              "- **A0 差异很大**：doubao 与 GLM 的 baseline 几乎全灭（3/20、3/20），",
              "  gpt-6.1-sol 12/20，MiniMax 4/20，Qwen 6/20，Kimi 1/20；DeepSeek v4-pro 2/20、flash 6/20。",
              "  说明“薄提示词下基线有多强”是模型特性，不是常数。",
              "- **DeepSeek 已有同四任务数据（legacy）**：v4-pro A0 2/20 → A1 17/20 → A2 20/20（修复 3/3）；",
              "  flash A0 6/20 → A1 12/20 → A2 20/20（修复 8/8）。**flash 有两个负向格子**：",
              "  T4 A1 0/5 低于 A0 1/5，T6 A1 4/5 低于 A0 5/5；修复后都到 5/5。",
              "  这直接说明“契约单独”和“契约+修复流水线”不能混为一谈；flash 的合并 Fisher p=0.111（不显著），",
              "  v4-pro p=3.36e-6。",
              "- **天花板效应普遍存在**：T6 capability 在 doubao/gpt-6.1-sol/Qwen 的 A0 已达 5/5，",
              "  GLM 3/5、Kimi 0/5、MiniMax 4/5；因此面板间比较“契约增量”时，",
              "  T6 的差值对基线强的模型天然更小。",
              "- **T3 syscall 是区分度最高的任务**：八个面板的 A0 都是 **0–1/5**；A1 除 Kimi（2/5）",
              "  外全部 **4–5/5**。Fisher 在 GLM/doubao/gpt-6.1-sol/MiniMax/Qwen/v4-pro/flash 七个面板上",
              "  名义显著（0.0079–0.0476），Kimi 0.444 是唯一例外。",
              "- **A2 最终态（A1 通过保留 + 修复覆盖）**：GLM 19/20、Kimi 18/20、doubao 20/20、",
              "  gpt-6.1-sol 20/20、MiniMax 19/20、Qwen 19/20；DeepSeek v4-pro/flash 都是 20/20（legacy，最多 2 轮修复）。",
              "  进入修复的单元数差别很大：GLM 3、Kimi 10、doubao 0、gpt-6.1-sol 0、MiniMax 4、Qwen 6、v4-pro 3、flash 8；",
              "  **doubao/gpt-6.1-sol 的 A2 等于 A1，不是修复器有效**。新批次修复单元的成功率：GLM 2/3、Kimi 8/10、",
              "  MiniMax 3/4、Qwen 5/6。",
              "",
              "## 5. 本对比能支持 / 不能支持", "",
              "**能支持**：在四个任务、八个模型面板（6 个新批次 + 2 个 DeepSeek legacy）、n=5/格、统一 oracle 下，",
              "契约显著提高隐藏义务通过率这一**方向**总体稳定；",
              "“契约暴露/消除薄提示词未写义务”的机制在各面板的 A0→A1 失败族里一致出现。",
              "",
              "**不能支持**：面板之间的**高低排序**，也不能把 DeepSeek legacy 的 A2（最多 2 轮修复）",
              "与新面板的一轮 A2 直接比较。批次日期、provider、推理档位、隔离层级（weak vs workflow）",
              "与 A2 分母都不同；MiniMax/Qwen 的弱隔离尤其可能让基线被提示词外的上下文影响。",
              "也不能把 A2 的差异解释为“修复器能力”：A1 已全过的面板没有修复机会。",
              "",
              "## 6. 数据来源", "",
              "| 面板 | 批次目录 | 结果表 | A1 全过? |", "|---|---|---|---|"]
    for name, d in data.items():
        t = d["cfg"]["table"] or "pairs.csv + analysis.json"
        a1 = totals[(name, "A1")]
        lines.append(f"| {name} | `{d['cfg']['dir']}` | `{t}` | "
                     f"{'yes' if a1[0] == a1[1] else 'no'} |")

    out = CE / "CROSS_MODEL_COMPARISON.md"
    out.write_text("\n".join(lines) + "\n")
    (CE / "cross_model_comparison.json").write_text(
        json.dumps({"totals": {f"{k[0]}/{k[1]}": v for k, v in totals.items()},
                    "fisher": summary}, indent=2, ensure_ascii=False) + "\n")
    print(out)
    print("\n".join(lines))


if __name__ == "__main__":
    main()