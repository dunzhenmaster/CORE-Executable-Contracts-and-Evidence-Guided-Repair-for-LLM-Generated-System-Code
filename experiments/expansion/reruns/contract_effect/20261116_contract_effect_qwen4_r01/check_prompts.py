#!/usr/bin/env python3
"""Verify each dispatched prompt matches the unit's PROMPT.md verbatim.

Reads the first user message from the session transcript, strips the host's
<qoder_delegated_input_sources> wrapper, and compares to PROMPT.md.
"""
import json, re
from pathlib import Path
B=Path(__file__).resolve().parent
GEN=Path("/tmp/20261116_contract_effect_qwen4_r01_qwen4-max")
T=Path.home()/".qoder-cn/projects/-root-vibe-coding--os---------------"
latest={}
for line in open(B/"dispatch_log.jsonl"):
    r=json.loads(line); latest[r["unit"]]=r
bad=0; checked=0
for unit,rec in sorted(latest.items()):
    sid=rec["session_id"]
    p=T/f"{sid}.jsonl"
    if not p.is_file():
        print(f"{unit}: transcript missing"); bad+=1; continue
    first=None
    for line in p.open(errors="replace"):
        r=json.loads(line)
        if r.get("type")=="user":
            c=r.get("message",{}).get("content",[])
            first="".join(x.get("text","") for x in c if isinstance(x,dict))
            break
    if first is None:
        print(f"{unit}: no user message"); bad+=1; continue
    first=re.sub(r"<qoder_delegated_input_sources>.*?</qoder_delegated_input_sources>\s*","",first,flags=re.S)
    if "contract+repair" in unit:
        task,_,run=unit.split("/")
        want=(B/"repair/qwen4-max"/task/run/"PROMPT.md").read_text()
    else:
        want=(GEN/unit/"PROMPT.md").read_text()
    checked+=1
    if first.strip()!=want.strip():
        bad+=1
        print(f"{unit}: MISMATCH")
        for i,(a,b) in enumerate(zip(first.splitlines(),want.splitlines())):
            if a!=b: print(f"  line {i+1}: sent={a[:80]!r} want={b[:80]!r}"); break
print(f"checked {checked}, mismatches {bad}")
