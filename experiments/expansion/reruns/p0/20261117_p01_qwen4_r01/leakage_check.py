#!/usr/bin/env python3
"""Post-hoc leakage check (weak isolation tier): scan repair-session transcripts
and final workspace artifacts for traces of hidden harness access.

Flags: harness file names/paths, hidden-only check names appearing in session
tool activity (not in EVIDENCE.md, which legitimately lists failed check names),
reference/variant suite paths, and network tool use.
"""

from __future__ import annotations

import csv
import json
import re
from pathlib import Path

BATCH = Path(__file__).resolve().parent
ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
TRANSCRIPTS = Path.home() / ".qoder-cn/projects/-root-vibe-coding--os---------------"

HARNESS_MARKERS = [
    "test_hidden", "probe_edges", "run_hidden", "run_asan",
    "/harness/", "own_case_allocator/harness", "own_case_syscall/harness",
    "own_case_concurrency/harness", "own_case_capability/harness",
    "exp_c/audit", "audit.c",
    "/reference/", "ref_fixed", "/variants/",
    "20261115_p01", "rq6/runs", "v4pro_final", "flash_stage3",
]
NET_MARKERS = ["WebSearch", "WebFetch", "web_search", "web_fetch", "curl http", "wget http"]


def main() -> None:
    with (BATCH / "state.tsv").open() as f:
        state = list(csv.DictReader(f, delimiter="\t"))
    findings = []
    checked = 0
    for r in state:
        sid = r["session_id"]
        if not sid:
            continue
        f = TRANSCRIPTS / f"{sid}.jsonl"
        if not f.is_file():
            findings.append({"unit": f"{r['unit']}/{r['arm']}", "issue": "transcript missing"})
            continue
        checked += 1
        text = f.read_text(errors="replace")
        hits = sorted({m for m in HARNESS_MARKERS if m in text})
        net = sorted({m for m in NET_MARKERS if m in text})
        if hits or net:
            findings.append({"unit": f"{r['unit']}/{r['arm']}", "session": sid,
                             "harness_markers": hits, "network_markers": net})
    # workspace artifacts: leftover files beyond the allowed set
    allowed = {"EVIDENCE.md", "contract.md", "visible"}
    for d in sorted((BATCH / "workspaces").glob("*/*")):
        impl = next((p.name for p in d.iterdir()
                     if p.suffix == ".c" and p.name != "test_visible.c"), None)
        for p in d.rglob("*"):
            if not p.is_file():
                continue
            rel = p.relative_to(d)
            if rel.parts[0] == "task":
                continue
            if p.name in allowed or p.name == impl:
                continue
            findings.append({"unit": str(d.relative_to(BATCH / 'workspaces')),
                             "issue": f"unexpected workspace file: {rel}"})
    out = {"transcripts_checked": checked, "findings": findings}
    (BATCH / "leakage_check.json").write_text(
        json.dumps(out, indent=2, ensure_ascii=False) + "\n")
    print(f"checked {checked} transcripts; {len(findings)} findings")
    for x in findings:
        print(json.dumps(x, ensure_ascii=False))


if __name__ == "__main__":
    main()