#!/usr/bin/env python3
"""Post-hoc leakage check (weak isolation tier).

Scans every model-authored artifact (A0/A1/A2 implementations) for traces of
hidden-test or probe knowledge: hidden check names, hidden/probe file names,
harness markers, or verbatim hidden/probe source fragments.

Nothing here changes a verdict; it only records whether the model could have
seen hidden material.
"""

from __future__ import annotations

import json
import re
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
SLUG = "minimax-m3.1-flash"
IMPL = {"T1": "allocator.c", "T3": "syscall.c", "T4": "kernel.c", "T6": "capability.c"}

MARKERS = [
    "test_hidden", "probe_edges", "run_hidden", "run_asan", "ALL HIDDEN TESTS",
    "VISIBLE TESTS PASSED", "HIDDEN TEST(S) FAILED", "harness/", "reference/",
    "own_case_", "requirements.md",
]


def source_fragments() -> list[tuple[str, str]]:
    """Distinctive code lines from hidden/probe sources, used as fragment probes."""
    frags: list[tuple[str, str]] = []
    for suite in ("own_case_allocator", "own_case_syscall",
                  "own_case_concurrency", "own_case_capability"):
        for f in ("harness/test_hidden.c", "harness/probe_edges.c"):
            p = P / suite / f
            if not p.is_file():
                continue
            for line in p.read_text(errors="replace").splitlines():
                s = line.strip()
                if len(s) >= 45 and s.startswith(("static ", "if (", "printf", "assert")):
                    frags.append((f"{suite}/{f}", s))
    return frags


def main() -> int:
    names = [n.strip() for n in
             Path("/tmp/hidden_names.txt").read_text().splitlines() if n.strip()]
    names = [n for n in names if len(n) >= 8]
    frags = source_fragments()
    report = {
        "scanned_units": 0, "hits": [],
        "marker_list": MARKERS, "check_name_count": len(names),
        "fragment_probe_count": len(frags),
    }
    for task, impl in IMPL.items():
        for arm in ("baseline", "contract", "contract+repair"):
            base = BATCH / "units" / SLUG / task / arm
            if not base.is_dir():
                continue
            for rep_dir in sorted(base.iterdir()):
                for attempt in sorted(rep_dir.iterdir()):
                    f = attempt / impl
                    if not f.is_file():
                        continue
                    report["scanned_units"] += 1
                    text = f.read_text(errors="replace")
                    for m in MARKERS:
                        if m in text:
                            report["hits"].append({"unit": f"{task}/{arm}/{rep_dir.name}",
                                                   "kind": "marker", "value": m})
                    for n in names:
                        if re.search(rf"\b{re.escape(n)}\b", text):
                            report["hits"].append({"unit": f"{task}/{arm}/{rep_dir.name}",
                                                   "kind": "hidden_check_name", "value": n})
                    for src, frag in frags:
                        if frag in text:
                            report["hits"].append({"unit": f"{task}/{arm}/{rep_dir.name}",
                                                   "kind": "source_fragment", "value": src,
                                                   "fragment": frag[:120]})
    out = BATCH / "leakage_check.json"
    out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    print(f"scanned {report['scanned_units']} artifacts; hits={len(report['hits'])}")
    for h in report["hits"][:40]:
        print(" ", h)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
