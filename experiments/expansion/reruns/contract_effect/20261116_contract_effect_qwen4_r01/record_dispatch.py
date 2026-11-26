#!/usr/bin/env python3
"""Record dispatch + host-side model identity for a unit session.

usage: record_dispatch.py UNIT SESSION_ID [STATUS] [NOTE]
UNIT like T1/baseline/run1. Reads the session's runtime-config record from the
local transcript, verifies model == qmodel_latest, writes dispatch.json into
the unit generation dir, appends dispatch_log.jsonl, and saves the raw
runtime-config line under logs/model_identity/.
"""
from __future__ import annotations

import json
import sys
from datetime import datetime, timezone
from pathlib import Path

BATCH = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复"
             "/experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01")
GEN = Path("/tmp/20261116_contract_effect_qwen4_r01_qwen4-max")
TRANSCRIPTS = Path.home() / ".qoder-cn/projects/-root-vibe-coding--os---------------"
EXPECTED_MODEL = "qmodel_latest"


def runtime_config(session_id: str) -> dict | None:
    p = TRANSCRIPTS / f"{session_id}.jsonl"
    if not p.is_file():
        return None
    last = None
    with p.open(errors="replace") as f:
        for line in f:
            if '"runtime-config"' in line:
                try:
                    r = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if r.get("type") == "runtime-config":
                    last = r
    return last


def main() -> int:
    unit, session = sys.argv[1], sys.argv[2]
    status = sys.argv[3] if len(sys.argv) > 3 else "dispatched"
    note = sys.argv[4] if len(sys.argv) > 4 else ""
    target_dir = Path(sys.argv[5]) if len(sys.argv) > 5 else GEN / unit
    rc = runtime_config(session)
    model = rc.get("model") if rc else None
    if model != EXPECTED_MODEL:
        print(f"MODEL MISMATCH for {unit}: {model!r} (expected {EXPECTED_MODEL}) — STOP")
        return 2
    ident_dir = BATCH / "logs/model_identity"
    ident_dir.mkdir(parents=True, exist_ok=True)
    (ident_dir / f"{unit.replace('/', '__')}__{session}.json").write_text(
        json.dumps(rc, ensure_ascii=False, indent=1) + "\n")
    rec = {
        "unit": unit,
        "session_id": session,
        "status": status,
        "model_requested": "Qwen4-Max",
        "model_key": EXPECTED_MODEL,
        "model_resolved": model,
        "reasoning_effort": rc.get("reasoningEffort"),
        "dispatch": "create_chat_session/agentic-session",
        "isolation_tier": "weak",
        "ts_utc": datetime.now(timezone.utc).isoformat(),
        "note": note,
    }
    with (BATCH / "dispatch_log.jsonl").open("a") as f:
        f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    dj = target_dir / "dispatch.json"
    hist = []
    if dj.is_file():
        hist = json.loads(dj.read_text()).get("history", [])
    hist.append(rec)
    dj.write_text(json.dumps({
        "unit": unit, "session_id": session, "mode": "agentic-session",
        "model_key": EXPECTED_MODEL, "model_display": "Qwen4-Max",
        "runtime_config": rc, "history": hist,
    }, ensure_ascii=False, indent=1) + "\n")
    print(f"recorded {unit} {session} {status} model={model}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())