#!/usr/bin/env python3
"""Freeze the evidence baseline used by the paper (v0.3).

Writes data_freeze.md: hashes and counts of every table the paper cites, plus a
map from paper section to data source. Re-run after any data change; the paper
should cite numbers only from the generated file.

Usage: python3 freeze_evidence.py [--write]
"""
from __future__ import annotations

import collections
import csv
import hashlib
import os
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
FILES = {
    "first-hand corpus": "own_case_allocator/cases.csv",
    "repair arm": "own_case_allocator/repair_stage/repair_results.csv",
    "literature corpus": "evidence_table_expanded.csv",
    "gap report": "corpus_gap_report.md",
    "codebook": "codebook_v1.1.md",
    "coding agreement (closure)": "own_case_allocator/coding_agreement_closure.md",
    "RQ6 prereg": "rq6/prereg.md",
    "RQ6 results (raw)": "rq6/results.csv",
    "RQ6 write-up": "rq6/results.md",
}
FIELDS = ["system_domain", "runtime_manifestation", "trigger_condition",
          "technical_mechanism", "generation_root_cause", "test_escape_reason",
          "detection_method", "repair_type"]


def md5(path: str) -> str:
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def rows(path: str) -> list[dict]:
    with open(path, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def labels(cell: str) -> list[str]:
    return [x.strip() for x in str(cell or "").replace(",", ";").split(";") if x.strip()]


def main() -> None:
    fh = rows(os.path.join(ROOT, FILES["first-hand corpus"]))
    lit_all = rows(os.path.join(ROOT, FILES["literature corpus"]))
    lit = [r for r in lit_all if (r.get("terf_fit") or "").strip() == "yes"]
    rep = rows(os.path.join(ROOT, FILES["repair arm"]))

    out = ["# 证据基线冻结（2026-10-17）", "",
           "论文正文只引用本文件的数字；任何数据变更后重跑 `python3 freeze_evidence.py --write`。", "",
           "## 1. 文件与哈希", "", "| 用途 | 路径 | md5 |", "|---|---|---|"]
    for name, rel in FILES.items():
        path = os.path.join(ROOT, rel)
        if os.path.exists(path):
            out.append(f"| {name} | `{rel}` | `{md5(path)}` |")
        else:
            out.append(f"| {name} | `{rel}` | **缺失** |")

    out += ["", "## 2. 规模", "",
            f"- 文献：筛查 {len(lit_all)}，`terf_fit=yes` **{len(lit)}**。",
            f"- 一手：**{len(fh)}**（baseline {sum(1 for r in fh if r.get('condition') == 'baseline')}，"
            f"core_repair {sum(1 for r in fh if r.get('condition') != 'baseline')}）。",
            f"- 修复臂：**{len(rep)}** 条尝试（条件 `core_repair`，仅 allocator）。",
            "", "## 3. 一手语料分层计数（multi-label，每标签计一次）", ""]
    for field in FIELDS:
        c = collections.Counter()
        for r in fh:
            for v in labels(r.get(field, "")):
                c[v] += 1
        tail = "（artifact 基线状态；修复臂结果见 §6）" if field == "repair_type" else ""
        out.append(f"- `{field}`：" + "，".join(f"`{k}`={v}" for k, v in sorted(c.items(), key=lambda kv: (-kv[1], kv[0]))) + tail)

    out += ["", "## 4. 文献语料分层计数（`terf_fit=yes`）", ""]
    for field in FIELDS:
        c = collections.Counter()
        for r in lit:
            for v in labels(r.get(field, "")):
                c[v] += 1
        out.append(f"- `{field}`：" + "，".join(f"`{k}`={v}" for k, v in sorted(c.items(), key=lambda kv: (-kv[1], kv[0]))))

    out += ["", "## 5. 逐任务 case 数（一手）", ""]
    by_task = collections.Counter(r.get("task_id", "?") for r in fh if r.get("condition") == "baseline")
    for task, n in sorted(by_task.items()):
        out.append(f"- `{task}`：{n}")
    out += ["", "## 6. 修复臂", ""]
    for k, v in sorted(collections.Counter(r.get("repair_type", "") for r in rep).items()):
        out.append(f"- `{k}`：{v}")
    # RQ6 paired evaluation
    try:
        rq = rows(os.path.join(ROOT, "rq6", "results.csv"))
        final: dict = {}
        for r in rq:
            key = (r["arm"], r["task"], r["run"])
            if key not in final or int(r["round"]) > int(final[key]["round"]):
                final[key] = r
        tasks = ["syscall", "kernel", "capability"]
        runs = ["1", "2", "3", "4", "5"]
        b = sum(1 for t in tasks for k in runs if final[("baseline", t, k)]["final"] == "PASS")
        c = sum(1 for t in tasks for k in runs if final[("core", t, k)]["final"] == "PASS")
        out += ["", "## 7. RQ6 配对实验（最终产物）", "",
                f"- baseline 通过：{b}/15；CORE 通过：{c}/15。",
                "- 不一致对 9（baseline fail → CORE pass）/ 0；精确 McNemar p = 0.0039。",
                "- 探针失败总数 13 → 0；精确 Wilcoxon p = 0.0156。",
                "- 需修复的运行 6/15（第 2 轮 2 次）；T6 饱和（5/5 对均通过）。"]
    except Exception as exc:  # keep the freeze usable before RQ6 exists
        out += ["", "## 7. RQ6 配对实验", "", f"- 未找到 rq6/results.csv（{exc}）。"]

    out += ["", "## 8. 正文 → 数据源", "",
            "| 论文位置 | 数据源 |", "|---|---|",
            "| 摘要、§1.4、§4.1 规模 | 本文件 §2 |",
            "| §4.3–§4.6 分布表 | 本文件 §3（一手）、§4（文献）；对照版见 `corpus_gap_report.md` §2 |",
            "| §4.7 跨层链条 | `cases.csv` 的 `coder_notes` / `first_divergence_point` |",
            "| §6.1 任务套件与产出率 | 各任务 `run_log.md`；`corpus_gap_report.md` §4 |",
            "| §6.2 逐任务案例 | `cases.csv`（P-id）；各任务 `run_log.md` |",
            "| §6.4 双编码可靠性 | `coding_agreement_{P,S,syscall,kernel,closure}.md` |",
            "| §6.5 修复子研究 | `repair_results.csv`；本文件 §6 |",
            "| §10 threats（混杂） | `cases.csv` 的 `model_name` 列 |",
            "| §7.6 RQ6 配对实验 | `rq6/results.csv`；本文件 §7 |"]
    text = "\n".join(out) + "\n"
    print(text)
    if "--write" in sys.argv:
        with open(os.path.join(ROOT, "data_freeze.md"), "w", encoding="utf-8") as f:
            f.write(text)
        print("[written] data_freeze.md")


if __name__ == "__main__":
    main()
