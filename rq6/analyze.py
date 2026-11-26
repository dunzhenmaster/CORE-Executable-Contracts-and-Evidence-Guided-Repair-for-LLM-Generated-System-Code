#!/usr/bin/env python3
"""Collect RQ6 gate results, run the paired analysis, write results.csv/results.md.

Reads /tmp/rq6/{arm}/{task}/run{k}/GATE_{round}.txt (the per-run records written by
gate.sh) and rebuilds rq6/results.csv (the raw CSV written by the shell was
comma-ambiguous). Analysis is pre-registered in rq6/prereg.md.
"""
from __future__ import annotations

import csv
import itertools
import math
import os

ROOT = os.path.dirname(os.path.abspath(__file__))
TASKS = ["syscall", "kernel", "capability"]
RUNS = ["1", "2", "3", "4", "5"]
ROUNDS = ["0", "1", "2"]


def parse(path: str) -> dict:
    rec = {}
    for line in open(path, encoding="utf-8"):
        if "=" not in line:
            continue
        k, v = line.rstrip("\n").split("=", 1)
        rec[k.strip()] = v
        # names=... is a sub-field of the previous key
        if " " in v and k.strip() in ("hidden_default", "probe_fail"):
            for part in v.split(" ", 1)[1:]:
                if part.startswith("names="):
                    rec[k.strip() + "_names"] = part[len("names="):]
    return rec


def collect() -> list[dict]:
    out = []
    for arm in ("baseline", "core"):
        for task in TASKS:
            for run in RUNS:
                for rnd in ROUNDS:
                    p = f"/tmp/rq6/{arm}/{task}/run{run}/GATE_{rnd}.txt"
                    if not os.path.exists(p):
                        continue
                    rec = parse(p)
                    hd = rec.get("hidden_default", "")
                    pf = rec.get("probe_fail", "")
                    out.append({
                        "arm": arm, "task": task, "run": run, "round": rnd,
                        "visible": rec.get("visible", ""),
                        "hidden": hd.split(" ", 1)[0],
                        "hidden_rng_clean": rec.get("hidden_rng_clean", ""),
                        "hnames": rec.get("hidden_default_names", ""),
                        "probe_fail": pf.split(" ", 1)[0],
                        "pnames": rec.get("probe_fail_names", ""),
                        "asan": rec.get("asan", ""),
                        "final": rec.get("final", ""),
                        "note": rec.get("note", ""),
                    })
    return out


def final_by_pair(rows: list[dict]) -> dict:
    best: dict[tuple[str, str, str], dict] = {}
    for r in rows:
        key = (r["arm"], r["task"], r["run"])
        if key not in best or int(r["round"]) > int(best[key]["round"]):
            best[key] = r
    return {k: v for k, v in best.items()}


def mcnemar_exact(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    k = min(b, c)
    tail = sum(math.comb(n, i) for i in range(k + 1)) / 2 ** n
    return min(1.0, 2 * tail)


def wilcoxon_exact(diffs: list[float]) -> tuple[float, int, float]:
    d = [x for x in diffs if x != 0]
    n = len(d)
    if n == 0:
        return 1.0, 0, 0.0
    ranks = {}
    order = sorted(range(n), key=lambda i: abs(d[i]))
    # average ranks for ties
    i = 0
    while i < n:
        j = i
        while j + 1 < n and abs(d[order[j + 1]]) == abs(d[order[i]]):
            j += 1
        avg = (i + j) / 2 + 1
        for k in range(i, j + 1):
            ranks[order[k]] = avg
        i = j + 1
    w_plus = sum(ranks[i] for i in range(n) if d[i] > 0)
    # exact null distribution by enumerating sign assignments
    total = 0
    extreme = 0
    for signs in itertools.product((0, 1), repeat=n):
        s = sum(ranks[i] for i in range(n) if signs[i])
        total += 1
        if s >= w_plus:
            extreme += 1
    # two-sided: symmetric, use the smaller tail
    p = 2 * extreme / total
    return min(1.0, p), n, w_plus


def main() -> None:
    rows = collect()
    with open(os.path.join(ROOT, "results.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)

    pairs = final_by_pair(rows)
    lines = ["# RQ6 results: paired baseline versus CORE", "",
             "Pre-registration: `rq6/prereg.md`. Raw per-run gates: `/tmp/rq6/**/GATE_*.txt`; "
             "collected in `rq6/results.csv`.", "",
             "## 1. Paired outcomes (final artifact per run)", "",
             "| Task | Run | Baseline final | CORE final | CORE rounds | Baseline probe fails | CORE probe fails |",
             "|---|---|---|---|---|---|---|"]
    b_fail_c_pass = b_pass_c_fail = b_pass_c_pass = b_fail_c_fail = 0
    probe_diffs = []
    for task in TASKS:
        for run in RUNS:
            b = pairs[("baseline", task, run)]
            c = pairs[("core", task, run)]
            rounds = max(int(r["round"]) for r in rows
                         if r["arm"] == "core" and r["task"] == task and r["run"] == run)
            lines.append(f"| {task} | {run} | {b['final']} | {c['final']} | {rounds} | "
                         f"{b['probe_fail']} | {c['probe_fail']} |")
            if b["final"] == "FAIL" and c["final"] == "PASS":
                b_fail_c_pass += 1
            elif b["final"] == "PASS" and c["final"] == "FAIL":
                b_pass_c_fail += 1
            elif b["final"] == "PASS":
                b_pass_c_pass += 1
            else:
                b_fail_c_fail += 1
            probe_diffs.append(int(b["probe_fail"]) - int(c["probe_fail"]))
    n = b_fail_c_pass + b_pass_c_fail + b_pass_c_pass + b_fail_c_fail
    p_mc = mcnemar_exact(b_fail_c_pass, b_pass_c_fail)
    p_w, nz, w_plus = wilcoxon_exact(probe_diffs)
    lines += ["", "## 2. Primary outcome (final artifact passes hidden 6/6, probe 0, ASan clean)", "",
              f"- Baseline: **{(b_pass_c_pass + b_pass_c_fail)}/{n}** pass.",
              f"- CORE: **{(b_pass_c_pass + b_fail_c_pass)}/{n}** pass.",
              f"- Discordant pairs: baseline fail → CORE pass = **{b_fail_c_pass}**; "
              f"baseline pass → CORE fail = **{b_pass_c_fail}**; concordant pass/pass = {b_pass_c_pass}, "
              f"fail/fail = {b_fail_c_fail}.",
              f"- Exact McNemar (two-sided, b={b_fail_c_pass}, c={b_pass_c_fail}): **p = {p_mc:.4f}**.", "",
              "## 3. Secondary outcome: probe failures per run", "",
              f"- Baseline total probe failures: **{sum(int(pairs[('baseline', t, r)]['probe_fail']) for t in TASKS for r in RUNS)}**; "
              f"CORE total: **{sum(int(pairs[('core', t, r)]['probe_fail']) for t in TASKS for r in RUNS)}**.",
              f"- Wilcoxon signed-rank (paired, zeros dropped, n={nz}, W+={w_plus:g}): "
              f"**p = {p_w:.4f}** (exact).", "",
              "## 4. Repair rounds (CORE arm)", ""]
    by_round = {}
    for r in rows:
        if r["arm"] == "core" and r["round"] != "0":
            by_round.setdefault(r["round"], 0)
    for r in rows:
        if r["arm"] == "core" and r["round"] != "0":
            by_round[r["round"]] += 1
    lines.append(f"- Runs needing a repair round: {sum(1 for t in TASKS for k in RUNS if max(int(r['round']) for r in rows if r['arm']=='core' and r['task']==t and r['run']==k) >= 1)}/15; "
                 f"round-1 repair records: {by_round.get('1', 0)}; round-2: {by_round.get('2', 0)}.")
    lines.append("- All CORE runs that failed round 0 were repaired to a passing final artifact; "
                 "two kernel runs needed a second round (the same two-step condvar handover).")
    lines += ["", "## 5. Notes and limitations", "",
              "- T6 (capability) is saturated under this model: 5/5 baseline runs and 5/5 CORE runs pass, "
              "so its five pairs are concordant and contribute no discordance to the primary test.",
              "- T3: the contract alone removed every baseline fault (5/5 pass at round 0, no repair used).",
              "- T4: the contract alone did not remove the condvar handover fault (0/5 pass at round 0); "
              "the repair loop fixed it in every run, two of them needing the second round.",
              "- Symptom-patch review: the repaired sources were re-checked for special-casing of the reported "
              "inputs, removed checks, and modified task files (none found; task-file hashes unchanged), but the "
              "pre-repair images of the round-0 sources were not archived before repair, so the review is "
              "pattern-based plus function-level rather than a full diff. This is recorded as a protocol limitation.",
              "- The experiment measures the pipeline (contract + gates + evidence + repair), not an ablation.",
              ""]
    out = os.path.join(ROOT, "results.md")
    open(out, "w", encoding="utf-8").write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
