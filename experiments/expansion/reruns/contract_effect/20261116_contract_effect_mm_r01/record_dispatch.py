#!/usr/bin/env python3
"""Append dispatch records to dispatch_log.jsonl.

usage: record_dispatch.py UNIT SESSION_ID [STATUS] [NOTE]
"""
from __future__ import annotations

import json
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

BATCH = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复"
             "/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01")

def main() -> int:
    unit, session = sys.argv[1], sys.argv[2]
    status = sys.argv[3] if len(sys.argv) > 3 else "dispatched"
    note = sys.argv[4] if len(sys.argv) > 4 else ""
    rec = {
        "unit": unit,
        "session_id": session,
        "status": status,
        "model_requested": "MiniMax-M3.1-Flash",
        "model_key": "mmodel",
        "model_resolved": "MiniMax-M3.1-Flash (session model inherited)",
        "dispatch": "create_chat_session/agentic-session",
        "isolation_tier": "weak",
        "ts_utc": datetime.now(timezone.utc).isoformat(),
        "note": note,
    }
    with (BATCH / "dispatch_log.jsonl").open("a") as f:
        f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    print(f"recorded {unit} {session} {status}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
