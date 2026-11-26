#!/usr/bin/env python3
"""Compute inter-coder agreement between two evidence-table codings.

Multi-label fields are compared as sets (order and separator do not matter).
Cohen's kappa is computed on the sorted, joined label set as a nominal
category. This is a pragmatic operationalization for multi-label fields and is
documented as such in the report.
"""

from __future__ import annotations

import argparse
import csv
import re
from collections import Counter
from pathlib import Path


ROOT = Path(__file__).resolve().parent

# Coding fields present in both files, in reporting order.
FIELDS = [
    "system_domain",
    "generation_mode",
    "tests_passed",
    "runtime_manifestation",
    "trigger_condition",
    "technical_mechanism",
    "generation_root_cause",
    "test_escape_reason",
    "detection_method",
    "repair_type",
    "confidence",
]

MULTI = {
    "tests_passed",
    "runtime_manifestation",
    "trigger_condition",
    "technical_mechanism",
    "generation_root_cause",
    "test_escape_reason",
    "detection_method",
}


def load(path: Path) -> dict[str, dict[str, str]]:
    with path.open(newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))
    return {row["id"].strip(): row for row in rows if row.get("id")}


def norm(value: str | None) -> frozenset[str]:
    """Normalize a cell into a frozenset of labels."""
    if value is None:
        return frozenset()
    text = str(value).strip()
    if not text:
        return frozenset()
    parts = re.split(r"[;,]", text)
    return frozenset(p.strip() for p in parts if p.strip())


def joined(value: str | None) -> str:
    return "+".join(sorted(norm(value))) or "<empty>"


def cohens_kappa(a: list[str], b: list[str]) -> float:
    """Cohen's kappa for two raters over nominal categories."""
    categories = sorted(set(a) | set(b))
    index = {c: i for i, c in enumerate(categories)}
    n = len(a)
    matrix = [[0] * len(categories) for _ in range(len(categories))]
    for x, y in zip(a, b):
        matrix[index[x]][index[y]] += 1

    observed = sum(matrix[i][i] for i in range(len(categories))) / n
    row = [sum(matrix[i]) for i in range(len(categories))]
    col = [sum(matrix[i][j] for i in range(len(categories))) for j in range(len(categories))]
    expected = sum(row[i] * col[i] for i in range(len(categories))) / (n * n)
    if expected == 1.0:
        return 1.0
    return (observed - expected) / (1.0 - expected)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--coder1", default=str(ROOT / "evidence_table_second_coder.csv"))
    parser.add_argument("--coder2", default=str(ROOT / "evidence_table_coderB_v1.1.csv"))
    args = parser.parse_args()

    coder1 = load(Path(args.coder1))
    coder2 = load(Path(args.coder2))
    ids = sorted(set(coder1) & set(coder2))
    if not ids:
        raise SystemExit("no shared cases found between the two inputs")

    print(f"cases compared: {len(ids)}")
    print()

    # Per-field summary.
    rows: list[list[str]] = []
    for field in FIELDS:
        a_joined = [joined(coder1[cid].get(field)) for cid in ids]
        b_joined = [joined(coder2[cid].get(field)) for cid in ids]
        agree = sum(x == y for x, y in zip(a_joined, b_joined))
        simple = agree / len(ids)
        kappa = cohens_kappa(a_joined, b_joined)
        rows.append([field, f"{simple:.3f}", f"{kappa:.3f}", f"{agree}/{len(ids)}"])

    print(f"{'field':<24} {'agreement':>10} {'kappa':>8} {'n_agree':>8}")
    print("-" * 52)
    for field, simple, kappa, n_agree in rows:
        print(f"{field:<24} {simple:>10} {kappa:>8} {n_agree:>8}")

    print()
    print("per-case disagreements (coder1 -> coder2):")
    for cid in ids:
        diffs: list[str] = []
        for field in FIELDS:
            a = norm(coder1[cid].get(field))
            b = norm(coder2[cid].get(field))
            if a != b:
                diffs.append(f"{field}: {a or '{}'} -> {b or '{}'}")
        if diffs:
            print(f"  {cid}:")
            for diff in diffs:
                print(f"      {diff}")


if __name__ == "__main__":
    main()
