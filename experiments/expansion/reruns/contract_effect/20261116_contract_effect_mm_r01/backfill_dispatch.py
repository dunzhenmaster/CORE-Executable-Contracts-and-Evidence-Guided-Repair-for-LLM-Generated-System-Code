#!/usr/bin/env python3
"""Backfill missing dispatch records from the host session transcripts.

Eight T3 units were dispatched without a dispatch_log entry, so their
dispatch.json had an empty session_id.  The host writes one transcript file
per delegated session under the project transcript directory; each transcript
names the unit's working directory, so the unit <-> session mapping can be
reconstructed exactly instead of guessed from timestamps.

Run after the generation phase, before attach_dispatch_records.py.
"""

from __future__ import annotations

import json
import os
import re
from datetime import datetime, timezone
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
TRANSCRIPTS = Path("/root/.qoder-cn/projects/-root-vibe-coding--os---------------")
GEN = Path("/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash")
PAT = re.compile(re.escape(str(GEN)) + r"/(T\d)/(baseline|contract|contract\+repair)/(run\d+)")


def norm(unit: str) -> str:
    parts = unit.split("/")
    if len(parts) == 3 and parts[2].startswith("run"):
        parts[2] = f"replicate-{int(parts[2][3:]):02d}"
    return "/".join(parts)


def main() -> int:
    # session id -> (unit, first_ts, last_ts)
    found: dict[str, tuple[str, str, str]] = {}
    for f in sorted(TRANSCRIPTS.glob("*.jsonl")):
        sid = f.stem
        units: set[str] = set()
        first = last = ""
        for line in f.open(errors="replace"):
            for m in PAT.findall(line):
                units.add(norm("/".join(m)))
            if not first:
                m = re.search(r'"timestamp":"([^"]+)"', line)
                if m:
                    first = m.group(1)
            m = re.search(r'"timestamp":"([^"]+)"', line)
            if m:
                last = m.group(1)
        if len(units) == 1:
            found[sid] = (units.pop(), first, last)

    logged: dict[str, dict] = {}
    by_unit = {v[0]: (k, v[1], v[2]) for k, v in found.items()}
    # drop records written by an earlier run of this script so the backfill
    # can be re-applied without duplicating units
    log_path = BATCH / "dispatch_log.jsonl"
    kept = []
    for line in log_path.read_text().splitlines():
        if not line.strip():
            continue
        rec = json.loads(line)
        if rec.get("note", "").startswith("dispatch record reconstructed"):
            continue
        kept.append(rec)
        key = norm(rec["unit"])
        prev = logged.get(key)
        if prev is None or rec.get("ts_utc", "") >= prev.get("ts_utc", ""):
            logged[key] = rec
    log_path.write_text("".join(json.dumps(r, ensure_ascii=False) + "\n"
                                for r in kept))

    added = 0
    for unit, (sid, first, last) in sorted(by_unit.items()):
        if unit in logged and logged[unit].get("session_id"):
            continue
        base = {
            "unit": unit,
            "session_id": sid,
            "model_requested": "MiniMax-M3.1-Flash",
            "model_key": "mmodel",
            "model_resolved": "MiniMax-M3.1-Flash (session model inherited)",
            "dispatch": "create_chat_session/agentic-session",
            "isolation_tier": "weak",
        }
        note = ("dispatch record reconstructed from the host session transcript "
                "(the record was missing at dispatch time)")
        records = [
            {**base, "status": "dispatched", "ts_utc": first,
             "note": note + "; session first activity"},
            {**base, "status": "completed", "ts_utc": last,
             "note": note + "; session last activity"},
        ]
        with log_path.open("a") as fh:
            for rec in records:
                fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
        added += 1
        print(f"backfilled {unit} <- {sid} ({first} .. {last})")

    print(f"backfilled {added} unit record(s)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
