#!/usr/bin/env python3
"""Finalize the gpt-6.1-sol P0-1 replication after controller-side verification:

1. append workflow run id + result-artifact hashes + gate summary to MANIFEST.json
   (idempotent: re-running replaces the 'run' block rather than duplicating it);
2. append a protocol-events section to REPORT.md summarizing PROTOCOL_LOG.md
   escalations (r0 questions answered without leaking contract semantics).

Run only after verify_sol.py and leakage_audit_sol.py have completed.
"""

from __future__ import annotations

import csv
import hashlib
import json
import re
from datetime import datetime, timezone
from pathlib import Path

BATCH = Path(__file__).resolve().parent
RUN_ID = "dwfrun-a53817da-0148-4ad0-a276-055cfb95a495"
ARTIFACTS = ["results.csv", "pairs.csv", "REPORT.md", "leakage_audit.json",
             "PROTOCOL_LOG.md", "PREREG.md", "DEVIATIONS.md",
             "verify_sol.py", "leakage_audit_sol.py"]


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    manifest_p = BATCH / "MANIFEST.json"
    manifest = json.loads(manifest_p.read_text())

    required = [a for a in ARTIFACTS if a != "REPORT.md"]
    missing = [a for a in required if not (BATCH / a).is_file()]
    if missing:
        raise SystemExit(f"missing artifacts, run verify+audit first: {missing}")

    with (BATCH / "results.csv").open() as f:
        rows = list(csv.DictReader(f))
    with (BATCH / "pairs.csv").open() as f:
        pairs = list(csv.DictReader(f))
    r0 = [r for r in rows if r["arm"] == "r0"]
    rc = [r for r in rows if r["arm"] == "rc"]
    audit = json.loads((BATCH / "leakage_audit.json").read_text())

    manifest["run"] = {
        "workflow_run_id": RUN_ID,
        "finalized_at_utc": datetime.now(timezone.utc).isoformat(),
        "units_in_results": len(rows),
        "pairs": len(pairs),
        "r0_pass": sum(1 for r in r0 if r["final"] == "PASS"),
        "rc_pass": sum(1 for r in rc if r["final"] == "PASS"),
        "impl_missing": audit["stats"]["impl_missing"],
        "impl_unchanged": audit["stats"]["impl_unchanged"],
        "leftover_findings": audit["stats"]["leftovers"],
        "hash_mismatch_findings": audit["stats"]["hash_mismatches"],
        "marker_hits": audit["stats"]["marker_hits"],
        "protected_tree_side_effects": audit["side_effects"],
        "artifact_sha256": {a: sha(BATCH / a) for a in ARTIFACTS},
    }
    manifest_p.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")

    # protocol-events section in REPORT.md
    log = (BATCH / "PROTOCOL_LOG.md").read_text()
    # keep the full block (header + body): dwfq ids live in the header lines
    events = re.findall(r"(## (E\d+)[^\n]*\n.*?)(?=\n## |\Z)", log, re.S)
    report_p = BATCH / "REPORT.md"
    report = report_p.read_text()
    marker = "## 协议事件（修复期升级问答）"
    head, _, _ = report.partition(marker)
    section = [marker, "",
               "强隔离工作流的升级问答通道是原批（DeepSeek 子代理无外部答疑）没有的交互面；",
               "主控对所有升级一律不传递工作目录之外的信息，r0 臂尤其不得获得契约层语义。",
               "完整记录见 `PROTOCOL_LOG.md`，问答原文留存于 workflow run 记录。", ""]
    for block, eid in events:
        qid = re.search(r"dwfq-[\w-]+", block)
        unit = re.search(r"提问单元：`([^`]+)`", block)
        arm = "rc" if "**rc" in block else "r0"
        section.append(f"- {eid}（{qid.group(0) if qid else '?'}，"
                       f"{unit.group(1) if unit else '?'}，{arm} 臂）："
                       f"拒绝提供契约/隐藏验证器语义，仅重述工作目录内可见事实。")
    section += ["",
                f"工作流 run id：`{RUN_ID}`；修复模型 openai/gpt-6.1-sol$enabled，"
                "64 个全新上下文 actor，单轮修复，无隐藏反馈。", ""]
    # write REPORT first; its hash must be computed over the final on-disk content
    report_p.write_text(head.rstrip() + "\n\n" + "\n".join(section))

    manifest["run"]["artifact_sha256"] = {a: sha(BATCH / a) for a in ARTIFACTS}
    manifest_p.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
    print("MANIFEST run block + REPORT protocol section written")


if __name__ == "__main__":
    main()
