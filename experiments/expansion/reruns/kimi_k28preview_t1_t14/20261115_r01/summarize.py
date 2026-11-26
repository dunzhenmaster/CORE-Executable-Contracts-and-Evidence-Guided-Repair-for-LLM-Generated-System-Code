#!/usr/bin/env python3
"""Summarise the Kimi K2.8 preview rerun: per-panel counts, failure tallies, per-unit rows."""

from __future__ import annotations

import csv
from collections import Counter, defaultdict
from pathlib import Path

BATCH = Path(__file__).resolve().parent
CSV = BATCH / "results.csv"
OUT = BATCH / "SUMMARY.md"

STATUSES = ["clean", "escaped", "visible-fail", "missing"]


def short(name: str) -> str:
    return name.split(":")[0].strip()


def main() -> int:
    rows = list(csv.DictReader(CSV.open()))
    panels: list[str] = []
    for row in rows:
        if row["panel"] not in panels:
            panels.append(row["panel"])

    lines: list[str] = ["# Kimi K2.8 preview T1–T14 复跑汇总", ""]
    lines.append("| 面板 | clean | escaped | visible-fail | missing | escaped/有效 |")
    lines.append("|---|---:|---:|---:|---:|---:|")
    totals = Counter()
    for panel in panels:
        sub = [r for r in rows if r["panel"] == panel]
        counts = Counter(r["final_status"] for r in sub)
        valid = len(sub) - counts.get("missing", 0)
        totals.update(counts)
        lines.append(
            f"| {panel} | {counts.get('clean', 0)} | {counts.get('escaped', 0)} | "
            f"{counts.get('visible-fail', 0)} | {counts.get('missing', 0)} | "
            f"{counts.get('escaped', 0)}/{valid} |")
    valid_total = len(rows) - totals.get("missing", 0)
    lines.append(
        f"| **合计** | **{totals.get('clean', 0)}** | **{totals.get('escaped', 0)}** | "
        f"**{totals.get('visible-fail', 0)}** | **{totals.get('missing', 0)}** | "
        f"**{totals.get('escaped', 0)}/{valid_total}** |")
    lines.append("")

    lines.append("## 逐单元")
    lines.append("")
    lines.append("| 面板 | 重复 | 状态 | hidden 失败 | seed 失败 | probe 失败 | ASan |")
    lines.append("|---|---:|---|---|---|---|---|")
    for row in rows:
        lines.append(
            f"| {row['panel']} | {row['replicate']} | {row['final_status']} | "
            f"{(row['hidden_failures'] or '-').replace('|', '/')} | "
            f"{(row['hidden_seed_failures'] or '-').replace('|', '/')[:160]} | "
            f"{(row['probe_failures'] or '-').replace('|', '/')[:220]} | "
            f"{row['asan_note'] or '-'} |")
    lines.append("")

    lines.append("## 失败项频次（每面板内，命中任一即计一次）")
    lines.append("")
    for panel in panels:
        sub = [r for r in rows if r["panel"] == panel]
        tally: Counter[str] = Counter()
        for row in sub:
            names = set()
            for field in ("hidden_failures", "probe_failures"):
                for item in row[field].split(";"):
                    item = item.strip()
                    if item:
                        names.add(short(item))
            for name in names:
                tally[name] += 1
        if tally:
            lines.append(f"### {panel}")
            lines.append("")
            for name, count in tally.most_common():
                lines.append(f"- {name}: {count}/{len(sub)}")
            lines.append("")

    OUT.write_text("\n".join(lines))
    print(f"wrote {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
