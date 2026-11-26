#!/usr/bin/env python3
"""Rebuild state.tsv from dispatch_log.jsonl (latest record per unit)."""
import json
from pathlib import Path
B=Path(__file__).resolve().parent
units=json.load(open(B/"units_matrix.json"))
latest={}
for line in open(B/"dispatch_log.jsonl"):
    r=json.loads(line); latest[r["unit"]]=r
rows=[]
for u in units:
    uid=f"{u['task']}/{u['arm']}/run{u['run']}"
    d=latest.get(uid)
    rows.append([uid,"Qwen4-Max",u["task"],u["arm"],str(u["run"]),"attempt-01",
                 d["status"] if d else "pending","",
                 d["ts_utc"] if d else "", "", "", "", d.get("note","") if d else ""])
with open(B/"state.tsv","w") as f:
    f.write("unit_id\tmodel\ttask\tarm\treplicate\tattempt\tstatus\tartifact_sha256\tstarted\tended\trounds\ttokens\tnote\n")
    for r in rows: f.write("\t".join(r)+"\n")
from collections import Counter
print(dict(Counter(r[6] for r in rows)))
