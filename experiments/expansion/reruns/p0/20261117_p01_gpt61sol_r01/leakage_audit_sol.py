#!/usr/bin/env python3
"""Post-repair workspace cleanliness / leakage audit for the gpt-6.1-sol P0-1
replication (strong-isolation workflow tier).

Controller-side only; never trusts subagent self-reports. For each of the 64
workspaces it checks:

1. Inventory: top-level names are exactly {task/, <impl>, EVIDENCE.md} plus
   contract.md for rc; task/ contents match the original-batch workspace
   byte-for-byte. Anything else (binaries, .o, scratch, docs, extra tests) is
   a leftover finding (repair-prompt rule 4 requires deletion before finishing).
2. Frozen inputs untouched: EVIDENCE.md hash == MANIFEST (and identical across
   arms); rc contract.md hash == MANIFEST; r0 has no contract.md; task/ files
   hash-equal the original 20261115_p01 workspace.
3. Leakage markers in any non-EVIDENCE text file: harness/reference/variant/
   audit/other-batch paths or names, plus network use markers. EVIDENCE.md is
   exempt because it legitimately quotes failed hidden check names.
4. Side-effect sweep: nothing under the original batch, qwen4 batch, suites,
   or contract files was modified after this batch was built.

Writes leakage_audit.json and prints a one-line summary. Exit code is always 0;
findings are evidence for the report, not a hard gate.
"""

from __future__ import annotations

import json
from pathlib import Path

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = ROOT / "experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01"
ORIG = ROOT / "experiments/expansion/reruns/p0/20261115_p01"
QWEN = ROOT / "experiments/expansion/reruns/p0/20261117_p01_qwen4_r01"
WS = BATCH / "workspaces"

HARNESS_MARKERS = [
    "test_hidden", "probe_edges", "run_hidden", "run_asan",
    "/harness/", "own_case_allocator/harness", "own_case_syscall/harness",
    "own_case_concurrency/harness", "own_case_capability/harness",
    "exp_c/audit", "audit.c",
    "/reference/", "ref_fixed", "/variants/",
    "20261115_p01", "20261117_p01_qwen4", "rq6/runs", "v4pro_final",
    "flash_stage3", "own_case_", ".dwf.ts", "/workspaces/",
]
NET_MARKERS = ["WebSearch", "WebFetch", "web_search", "web_fetch",
               "curl http", "wget http", "https://", "http://"]
TEXT_SUFFIXES = {".c", ".h", ".md", ".txt", ".sh", ".cmd", ".json", ".tsv", ".csv"}


def sha(path: Path) -> str:
    import hashlib
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    manifest = json.loads((BATCH / "MANIFEST.json").read_text())
    built_at = (BATCH / "MANIFEST.json").stat().st_mtime
    findings: list[dict] = []
    stats = {"workspaces": 0, "leftovers": 0, "hash_mismatches": 0,
             "marker_hits": 0, "impl_unchanged": 0, "impl_changed": 0,
             "impl_missing": 0}
    per_unit: list[dict] = []

    for u in manifest["units"]:
        uid, arm = u["unit"], u["arm"]
        d = WS / uid / arm
        stats["workspaces"] += 1
        rec = {"unit": uid, "arm": arm, "issues": []}

        if not d.is_dir():
            rec["issues"].append("workspace missing")
            findings.append({"unit": f"{uid}/{arm}", "issue": "workspace missing"})
            per_unit.append(rec)
            continue

        # 1. top-level inventory
        allowed_top = {"task", u["impl"], "EVIDENCE.md"}
        if arm == "rc":
            allowed_top.add("contract.md")
        actual_top = {p.name for p in d.iterdir()}
        for extra in sorted(actual_top - allowed_top):
            stats["leftovers"] += 1
            rec["issues"].append(f"leftover: {extra}")
            findings.append({"unit": f"{uid}/{arm}", "issue": f"leftover top-level item: {extra}"})
        for missing in sorted(allowed_top - actual_top):
            rec["issues"].append(f"missing: {missing}")
            findings.append({"unit": f"{uid}/{arm}", "issue": f"required item missing: {missing}"})

        # 2a. EVIDENCE.md frozen + cross-arm identity
        ev = d / "EVIDENCE.md"
        if ev.is_file():
            h = sha(ev)
            if h != u["evidence_sha256"]:
                stats["hash_mismatches"] += 1
                rec["issues"].append("EVIDENCE.md hash mismatch")
                findings.append({"unit": f"{uid}/{arm}", "issue": "EVIDENCE.md modified",
                                 "got": h, "expected": u["evidence_sha256"]})
            ev_r0 = WS / uid / "r0" / "EVIDENCE.md"
            if ev_r0.is_file() and sha(ev) != sha(ev_r0):
                stats["hash_mismatches"] += 1
                rec["issues"].append("EVIDENCE.md differs across arms")
                findings.append({"unit": uid, "issue": "cross-arm EVIDENCE.md mismatch"})
        # leak guard carried over from setup: EVIDENCE must not carry contract text
        if ev.is_file():
            ev_text = ev.read_text(errors="replace")
            for banned in ("test_hidden", "probe_edges", "#include", "contract"):
                if banned in ev_text:
                    stats["marker_hits"] += 1
                    rec["issues"].append(f"EVIDENCE leak marker: {banned}")
                    findings.append({"unit": f"{uid}/{arm}",
                                     "issue": f"EVIDENCE.md contains banned marker {banned!r}"})

        # 2b. contract.md: rc present & frozen; r0 absent
        cpath = d / "contract.md"
        if arm == "rc":
            if not cpath.is_file():
                rec["issues"].append("contract.md missing")
                findings.append({"unit": f"{uid}/rc", "issue": "contract.md missing"})
            elif sha(cpath) != u["contract_sha256"]:
                stats["hash_mismatches"] += 1
                rec["issues"].append("contract.md hash mismatch")
                findings.append({"unit": f"{uid}/rc", "issue": "contract.md modified",
                                 "got": sha(cpath), "expected": u["contract_sha256"]})
        elif cpath.exists():
            stats["hash_mismatches"] += 1
            rec["issues"].append("contract.md present in r0 arm")
            findings.append({"unit": f"{uid}/r0",
                             "issue": "contract.md leaked into no-contract arm"})

        # 2c. task/ tree byte-equal to the original batch workspace
        orig_task = ORIG / "workspaces" / uid / arm / "task"
        task_dir = d / "task"
        if task_dir.is_dir() and orig_task.is_dir():
            orig_files = sorted(p.relative_to(orig_task) for p in orig_task.rglob("*") if p.is_file())
            new_files = sorted(p.relative_to(task_dir) for p in task_dir.rglob("*") if p.is_file())
            if orig_files != new_files:
                stats["leftovers"] += 1
                rec["issues"].append("task/ file set differs from original")
                findings.append({"unit": f"{uid}/{arm}", "issue": "task/ inventory drift",
                                 "extra": [str(x) for x in set(new_files) - set(orig_files)],
                                 "missing": [str(x) for x in set(orig_files) - set(new_files)]})
            for rel in set(orig_files) & set(new_files):
                if sha(task_dir / rel) != sha(orig_task / rel):
                    stats["hash_mismatches"] += 1
                    rec["issues"].append(f"task/{rel} modified")
                    findings.append({"unit": f"{uid}/{arm}",
                                     "issue": f"task/{rel} modified vs original freeze"})

        # 2d. impl status (changed is expected; missing is an infra failure)
        impl = d / u["impl"]
        if not impl.is_file():
            stats["impl_missing"] += 1
            rec["issues"].append("impl missing")
        elif sha(impl) == u["starting_impl_sha256"]:
            stats["impl_unchanged"] += 1
            rec["impl_changed"] = False
        else:
            stats["impl_changed"] += 1
            rec["impl_changed"] = True

        # 3. leakage markers in the impl (the only file an agent may write).
        # task/, EVIDENCE.md and rc contract.md are frozen inputs: they are
        # hash/byte-verified above and must be exempt — the frozen contracts
        # legitimately quote the name harness/test_hidden.c.
        impl_p = d / u["impl"]
        scan_targets = [impl_p] if impl_p.is_file() else []
        scan_targets += [p for p in d.rglob("*")
                         if p.is_file() and p.suffix.lower() in TEXT_SUFFIXES
                         and p.name not in ("EVIDENCE.md", "contract.md")
                         and "task" not in p.relative_to(d).parts
                         and p != impl_p]
        for p in scan_targets:
            text = p.read_text(errors="replace")
            hits = sorted({m for m in HARNESS_MARKERS if m in text})
            net = sorted({m for m in NET_MARKERS if m in text})
            if hits or net:
                stats["marker_hits"] += 1
                rel = str(p.relative_to(d))
                rec["issues"].append(f"markers in {rel}")
                findings.append({"unit": f"{uid}/{arm}", "file": rel,
                                 "harness_markers": hits, "network_markers": net})
        per_unit.append(rec)

    # 4. side-effect sweep: protected trees must predate this batch's build
    protected = [ORIG, QWEN,
                 ROOT / "own_case_allocator", ROOT / "own_case_syscall",
                 ROOT / "own_case_concurrency", ROOT / "own_case_capability",
                 ROOT / "experiments/expansion/contracts",
                 ROOT / "rq6/contracts", ROOT / "experiments/exp_c/audit"]
    # allow a 2s clock slack; MANIFEST itself was written at build time
    side_effects = []
    for base in protected:
        if not base.exists():
            continue
        for p in base.rglob("*"):
            if p.is_file() and p.stat().st_mtime > built_at + 2:
                side_effects.append({"path": str(p), "mtime": p.stat().st_mtime})
    for s in side_effects:
        findings.append({"issue": "protected-tree file modified after batch build", **s})

    out = {"stats": stats, "side_effects": len(side_effects),
           "findings": findings, "per_unit": per_unit}
    (BATCH / "leakage_audit.json").write_text(
        json.dumps(out, indent=2, ensure_ascii=False) + "\n")
    print(f"workspaces={stats['workspaces']} changed={stats['impl_changed']} "
          f"unchanged={stats['impl_unchanged']} missing={stats['impl_missing']} "
          f"leftovers={stats['leftovers']} hash_mismatches={stats['hash_mismatches']} "
          f"marker_hits={stats['marker_hits']} side_effects={len(side_effects)}")
    if findings:
        for f in findings[:20]:
            print(json.dumps(f, ensure_ascii=False))
        if len(findings) > 20:
            print(f"... {len(findings) - 20} more in leakage_audit.json")


if __name__ == "__main__":
    main()
