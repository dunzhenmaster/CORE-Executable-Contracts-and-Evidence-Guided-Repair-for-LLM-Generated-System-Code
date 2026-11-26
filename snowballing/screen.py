#!/usr/bin/env python3
"""Screen the snowballed candidates for relevance to TERF.

Tiers: likely (AI generation + system code + runtime failure/repair evidence),
relevant (two of the three), background (one), no (none). Writes
snowballing/screened.csv (all candidates with the reason) and
snowballing/shortlist.md (the likely + relevant tiers, for manual screening).

Usage: python3 snowballing/screen.py
"""
from __future__ import annotations

import csv
import json
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
AI = ["llm", "large language model", "language model", "ai-generated", "ai generated",
      "agent", "agents", "copilot", "code generation", "code generator", "vibe coding",
      "gpt", "codex", "claude", "gemini", "neural", "transformer", "chatgpt", "llm-based"]
SYS = ["kernel", "operating system", "os ", "driver", "scheduler", "allocator", "compiler",
       "runtime", "file system", "filesystem", "network stack", "syscall", "system call",
       "embedded", "firmware", "bootloader", "hypervisor", "gpu kernel", "cuda", "system software",
       "systems code", "low-level", "memory management", "device", "interrupt", "concurrency"]
FAIL = ["bug", "fault", "crash", "failure", "error", "vulnerab", "repair", "patch", "debug",
        "correctness", "verification", "benchmark", "test", "defect", "regression", "exploit"]
EVAL = ["benchmark", "evaluation", "empirical", "study", "measure", "dataset", "suite"]


def hits(text: str, words: list[str]) -> list[str]:
    t = (text or "").lower()
    return [w for w in words if w in t]


def main() -> None:
    cands = json.load(open(os.path.join(ROOT, "snowballing", "candidates.json"), encoding="utf-8"))
    rows = []
    for c in cands:
        title, abstract = c.get("title", ""), c.get("abstract") or ""
        a = hits(title, AI) + hits(abstract, AI)[:3]
        s_t, s_a = hits(title, SYS), hits(abstract, SYS)[:3]
        f_t, f_a = hits(title, FAIL), hits(abstract, FAIL)[:3]
        e = hits(title, EVAL) + hits(abstract, EVAL)[:2]
        score = 3 * bool(a) + 3 * bool(s_t) + 2 * bool(s_a) + 3 * bool(f_t) + 2 * bool(f_a) + 1 * bool(e)
        if a and (s_t or s_a) and (f_t or f_a):
            tier = "likely"
        elif (a and (f_t or f_a)) or ((s_t or s_a) and (f_t or f_a) and a):
            tier = "relevant"
        elif a or (f_t and s_t):
            tier = "background"
        else:
            tier = "no"
        rows.append({"title": title, "year": c.get("year") or "", "arxiv": c.get("arxiv") or "",
                     "venue": (c.get("venue") or "")[:40], "score": score, "tier": tier,
                     "ai": ",".join(sorted(set(a))[:4]), "sys": ",".join(sorted(set(s_t + s_a))[:4]),
                     "fail": ",".join(sorted(set(f_t + f_a))[:4]),
                     "from": ";".join(c.get("from", [])[:3]),
                     "abstract": abstract[:400].replace("\n", " ")})
    rows.sort(key=lambda r: (-r["score"], r["title"]))
    with open(os.path.join(ROOT, "snowballing", "screened.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)

    tiers = {}
    for r in rows:
        tiers[r["tier"]] = tiers.get(r["tier"], 0) + 1
    short = [r for r in rows if r["tier"] in ("likely", "relevant")]
    with open(os.path.join(ROOT, "snowballing", "shortlist.md"), "w", encoding="utf-8") as f:
        f.write("# Snowballing shortlist (likely + relevant)\n\n")
        f.write(f"candidates: {len(rows)}; " + ", ".join(f"{k}={v}" for k, v in tiers.items()) + "\n\n")
        for r in short:
            f.write(f"- **{r['title']}** ({r['year']}) arXiv:{r['arxiv']} score={r['score']}\n")
            f.write(f"  - ai: {r['ai']} | sys: {r['sys']} | fail: {r['fail']}\n")
            f.write(f"  - from: {r['from']}\n")
            if r["abstract"]:
                f.write(f"  - {r['abstract'][:260]}\n")
    print("tiers:", tiers, "| shortlist:", len(short))


if __name__ == "__main__":
    main()
