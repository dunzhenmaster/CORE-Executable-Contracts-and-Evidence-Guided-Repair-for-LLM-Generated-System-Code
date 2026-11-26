#!/usr/bin/env python3
"""Attach PROMPT.md and dispatch.json to each frozen unit directory.

PROMPT.md is the verbatim rendered prompt that was dispatched (copied from the
generation directory).  dispatch.json records the session id, the model as
dispatched and as resolved, the isolation tier and the timestamps.
"""

from __future__ import annotations

import json
import shutil
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
GEN = Path("/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash")
SLUG = "minimax-m3.1-flash"
IMPL = {"T1": "allocator.c", "T3": "syscall.c", "T4": "kernel.c", "T6": "capability.c"}


def norm(unit: str) -> str:
    """Normalize 'T1/baseline/run3' to 'T1/baseline/replicate-03'."""
    parts = unit.split("/")
    if len(parts) == 3 and parts[2].startswith("run"):
        parts[2] = f"replicate-{int(parts[2][3:]):02d}"
    return "/".join(parts)


def main() -> int:
    disp: dict[str, dict] = {}
    disp_ts: dict[str, dict] = {}
    log = BATCH / "dispatch_log.jsonl"
    if log.is_file():
        for line in log.read_text().splitlines():
            if not line.strip():
                continue
            rec = json.loads(line)
            key = norm(rec["unit"])
            prev = disp.get(key)
            # keep the record of the last attempt (a retry supersedes the
            # earlier infra-failed dispatch for the same unit)
            if prev is None or rec.get("ts_utc", "") >= prev.get("ts_utc", ""):
                disp[key] = rec
            # separately track the dispatch timestamp and the completion
            # timestamp: the last record is not necessarily the dispatch one
            stamps = disp_ts.setdefault(key, {})
            ts = rec.get("ts_utc", "")
            if ts and ts < stamps.get("first_seen", ts):
                stamps["first_seen"] = ts
            if rec.get("status") in ("dispatched", "running"):
                if "dispatched" not in stamps or ts < stamps["dispatched"]:
                    stamps["dispatched"] = ts
            if rec.get("status") in ("done", "completed"):
                if ts >= stamps.get("completed", ""):
                    stamps["completed"] = ts

    n = 0
    for task in ("T1", "T3", "T4", "T6"):
        for arm in ("baseline", "contract", "contract+repair"):
            base = BATCH / "units" / SLUG / task / arm
            if not base.is_dir():
                continue
            for rep_dir in sorted(base.iterdir()):
                for attempt in sorted(rep_dir.iterdir()):
                    if not attempt.is_dir():
                        continue
                    rep = int(rep_dir.name.split("-")[1])
                    unit = f"{task}/{arm}/replicate-{rep:02d}"
                    src_prompt = None
                    if arm in ("baseline", "contract"):
                        src_prompt = GEN / task / arm / f"run{rep}" / "PROMPT.md"
                    else:
                        src_prompt = (BATCH / "repair" / SLUG / task / f"run{rep}"
                                     / "PROMPT.md")
                    if src_prompt and src_prompt.is_file():
                        shutil.copy2(src_prompt, attempt / "PROMPT.md")
                    src_evidence = (BATCH / "repair" / SLUG / task / f"run{rep}"
                                    / "EVIDENCE.md")
                    if arm == "contract+repair" and src_evidence.is_file():
                        shutil.copy2(src_evidence, attempt / "EVIDENCE.md")
                    rec = disp.get(unit, {})
                    stamps = disp_ts.get(unit, {})
                    (attempt / "dispatch.json").write_text(json.dumps({
                        "unit": unit,
                        "task": task, "arm": arm, "replicate": rep,
                        "session_id": rec.get("session_id", ""),
                        "model_requested": "MiniMax-M3.1-Flash",
                        "model_key_requested": "mmodel",
                        "model_resolved": rec.get(
                            "model_resolved",
                            "MiniMax-M3.1-Flash (session model inherited)"),
                        "dispatch": rec.get("dispatch", ""),
                        "isolation_tier": "weak",
                        "dispatched_at_utc": stamps.get(
                            "dispatched", stamps.get("first_seen",
                                                    rec.get("ts_utc", ""))),
                        "completed_at_utc": stamps.get("completed", ""),
                        "status": rec.get("status", ""),
                        "note": rec.get("note", ""),
                    }, indent=2, ensure_ascii=False) + "\n")
                    n += 1
    print(f"attached PROMPT.md/dispatch.json to {n} frozen unit dirs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
