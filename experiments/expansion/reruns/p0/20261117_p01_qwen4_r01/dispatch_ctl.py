#!/usr/bin/env python3
"""Dispatch bookkeeping for 20261117_p01_qwen4_r01.

Usage:
  python3 dispatch_ctl.py init                 # build state.tsv (64 units, pending)
  python3 dispatch_ctl.py next [N]             # print next N pending units (unit arm prompt_path)
  python3 dispatch_ctl.py record <unit> <arm> <session_id> [attempt]
  python3 dispatch_ctl.py identity <unit> <arm> <session_id>   # capture runtime-config; hard-stop if wrong model
  python3 dispatch_ctl.py done <unit> <arm> <status>           # completed|missing|failed
  python3 dispatch_ctl.py status               # summary
"""

from __future__ import annotations

import csv
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

BATCH = Path(__file__).resolve().parent
STATE = BATCH / "state.tsv"
LOG = BATCH / "dispatch_log.jsonl"
IDENT = BATCH / "logs/model_identity"
TRANSCRIPTS = Path.home() / ".qoder-cn/projects/-root-vibe-coding--os---------------"
EXPECTED_MODEL = "qmodel_latest"
FIELDS = ["unit", "arm", "status", "session_id", "attempt", "model_resolved", "ts_utc"]


def load() -> list[dict]:
    with STATE.open() as f:
        return list(csv.DictReader(f, delimiter="\t"))


def save(rows: list[dict]) -> None:
    with STATE.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=FIELDS, delimiter="\t")
        w.writeheader()
        w.writerows(rows)


def log(entry: dict) -> None:
    entry["ts_utc"] = datetime.now(timezone.utc).isoformat()
    with LOG.open("a") as f:
        f.write(json.dumps(entry, ensure_ascii=False) + "\n")


def init() -> None:
    if STATE.exists():
        raise SystemExit("state.tsv exists; refusing to re-init")
    manifest = json.loads((BATCH / "MANIFEST.json").read_text())
    rows = [{"unit": u["unit"], "arm": u["arm"], "status": "pending",
             "session_id": "", "attempt": "1", "model_resolved": "", "ts_utc": ""}
            for u in manifest["units"]]
    save(rows)
    print(f"initialized {len(rows)} units")


def find(rows, unit, arm):
    for r in rows:
        if r["unit"] == unit and r["arm"] == arm:
            return r
    raise SystemExit(f"unknown unit {unit}/{arm}")


def main() -> None:
    cmd = sys.argv[1]
    if cmd == "init":
        init()
        return
    rows = load()
    if cmd == "next":
        n = int(sys.argv[2]) if len(sys.argv) > 2 else 3
        manifest = json.loads((BATCH / "MANIFEST.json").read_text())
        pmap = {(u["unit"], u["arm"]): u["prompt_path"] for u in manifest["units"]}
        out = [r for r in rows if r["status"] == "pending"][:n]
        for r in out:
            print(f"{r['unit']}\t{r['arm']}\t{pmap[(r['unit'], r['arm'])]}")
        if not out:
            print("(none pending)")
    elif cmd == "record":
        unit, arm, sid = sys.argv[2:5]
        attempt = sys.argv[5] if len(sys.argv) > 5 else "1"
        r = find(rows, unit, arm)
        r.update(status="dispatched", session_id=sid, attempt=attempt,
                 ts_utc=datetime.now(timezone.utc).isoformat())
        save(rows)
        log({"unit": f"{unit}/{arm}", "session_id": sid, "status": "dispatched",
             "model_requested": "Qwen4-Max", "model_key": EXPECTED_MODEL,
             "dispatch": "create_chat_session/agentic-session",
             "isolation_tier": "weak", "attempt": attempt})
        print(f"recorded {unit}/{arm} -> {sid}")
    elif cmd == "identity":
        unit, arm, sid = sys.argv[2:5]
        f = TRANSCRIPTS / f"{sid}.jsonl"
        if not f.is_file():
            raise SystemExit(f"transcript not found yet: {f}")
        cfgs = [json.loads(ln) for ln in f.read_text().splitlines()
                if ln.strip() and '"runtime-config"' in ln]
        if not cfgs:
            raise SystemExit(f"no runtime-config in {f}")
        cfg = cfgs[-1]
        (IDENT / f"{unit}--{arm}.json").write_text(
            json.dumps(cfg, ensure_ascii=False) + "\n")
        model = cfg.get("model")
        r = find(rows, unit, arm)
        r["model_resolved"] = model or ""
        save(rows)
        log({"unit": f"{unit}/{arm}", "session_id": sid, "status": "identity",
             "model_resolved": model, "reasoning_effort": cfg.get("reasoningEffort")})
        if model != EXPECTED_MODEL:
            raise SystemExit(f"HARD STOP: {unit}/{arm} model={model} != {EXPECTED_MODEL}")
        print(f"identity ok: {unit}/{arm} model={model}")
    elif cmd == "done":
        unit, arm, status = sys.argv[2:5]
        r = find(rows, unit, arm)
        r.update(status=status, ts_utc=datetime.now(timezone.utc).isoformat())
        save(rows)
        log({"unit": f"{unit}/{arm}", "session_id": r["session_id"], "status": status})
        print(f"done {unit}/{arm}: {status}")
    elif cmd == "report":
        unit, arm, sid = sys.argv[2:5]
        f = TRANSCRIPTS / f"{sid}.jsonl"
        last = None
        for ln in f.read_text().splitlines():
            d = json.loads(ln)
            if d.get("type") == "assistant":
                c = d.get("message", {}).get("content", [])
                txt = "".join(x.get("text", "") for x in c
                              if isinstance(x, dict) and x.get("type") == "text")
                if txt.strip():
                    last = txt
        (BATCH / "logs" / f"report--{unit}--{arm}.md").write_text(last or "(empty)")
        print((last or "(no assistant text)")[-1200:])
    elif cmd == "status":
        from collections import Counter
        c = Counter(r["status"] for r in rows)
        print(dict(c))
        bad = [r for r in rows if r["model_resolved"] and r["model_resolved"] != EXPECTED_MODEL]
        if bad:
            print("MODEL MISMATCH:", bad)
    else:
        raise SystemExit(f"unknown cmd {cmd}")


if __name__ == "__main__":
    main()