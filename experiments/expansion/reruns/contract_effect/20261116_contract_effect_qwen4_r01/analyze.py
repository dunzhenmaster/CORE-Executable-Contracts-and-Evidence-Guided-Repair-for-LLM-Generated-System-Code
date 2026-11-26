#!/usr/bin/env python3
"""Analysis for the Qwen4-Max contract-effect batch.

A0(baseline) vs A1(contract): UNPAIRED, per-task Fisher exact + Wilson 95% CI.
A1(contract) vs A2(contract+repair): PAIRED exact McNemar on repairable units.
No naive cross-task pooling. p-values exploratory.
"""
from __future__ import annotations
import csv, json, math
from pathlib import Path
from scipy.stats import fisher_exact, binomtest

B = Path(__file__).resolve().parent
TASKS = ["T1", "T3", "T4", "T6"]
NAMES = {"T1": "allocator", "T3": "syscall", "T4": "concurrency", "T6": "capability"}


def read_csv(p):
    with p.open(newline="") as f:
        return list(csv.DictReader(f))


def wilson(k, n, z=1.959963985):
    if n == 0:
        return (0.0, 0.0)
    p = k / n
    d = 1 + z * z / n
    c = (p + z * z / (2 * n)) / d
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / d
    return (max(0.0, c - h), min(1.0, c + h))


def main():
    gen = read_csv(B / "results_generation.csv")
    rep = read_csv(B / "results_repair.csv")

    # index generation by (task, arm, replicate)
    g = {(r["task"], r["arm"], int(r["replicate"])): r for r in gen}
    a2 = {(r["task"], int(r["replicate"])): r for r in rep}

    # combined long results
    long_rows = []
    for r in gen:
        long_rows.append({
            "task": r["task"], "suite": NAMES[r["task"]], "arm": r["arm"],
            "replicate": r["replicate"], "visible": r["visible"], "hidden": r["hidden"],
            "seeds_clean": r["seeds_clean"], "probe": r["probe"], "asan": r["asan"],
            "final": r["final"], "failure_names": r["failure_names"],
            "artifact_sha256": r["artifact_sha256"],
        })
    for r in rep:
        long_rows.append({
            "task": r["task"], "suite": NAMES[r["task"]], "arm": "contract+repair",
            "replicate": r["replicate"], "visible": r["visible"], "hidden": r["hidden"],
            "seeds_clean": r["seeds_clean"], "probe": r["probe"], "asan": r["asan"],
            "final": r["final"], "failure_names": r["failure_names"],
            "artifact_sha256": r["artifact_sha256"],
        })
    with (B / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(long_rows[0]))
        w.writeheader(); w.writerows(long_rows)

    stats = {"model": "Qwen4-Max", "reasoning_variant": "high-default",
             "isolation_tier": "weak", "n_per_arm": 5, "tasks": {}}

    # per-task A0 vs A1 (unpaired)
    for t in TASKS:
        a0 = [g[(t, "baseline", i)] for i in range(1, 6)]
        a1 = [g[(t, "contract", i)] for i in range(1, 6)]
        a0p = sum(r["final"] == "PASS" for r in a0)
        a1p = sum(r["final"] == "PASS" for r in a1)
        table = [[a0p, 5 - a0p], [a1p, 5 - a1p]]
        odds, p = fisher_exact(table)
        # A2 final pass count for contract arm (original pass + repaired pass)
        a2p = a1p
        for i in range(1, 6):
            if (t, i) in a2:
                # this replicate entered repair (was A1 FAIL); replace outcome
                if a2[(t, i)]["final"] == "PASS":
                    a2p += 1
        stats["tasks"][t] = {
            "suite": NAMES[t],
            "A0_pass": a0p, "A1_pass": a1p, "A2_pass": a2p,
            "A0_wilson95": wilson(a0p, 5), "A1_wilson95": wilson(a1p, 5),
            "A2_wilson95": wilson(a2p, 5),
            "fisher_table_A0_A1": table,
            "fisher_odds_ratio": (None if math.isinf(odds) else odds),
            "fisher_p_two_sided": p,
            "A0_failures": sorted({n.strip() for r in a0 if r["final"] != "PASS"
                                   for n in r["failure_names"].split(";") if n.strip()}),
            "A1_failures": sorted({n.strip() for r in a1 if r["final"] != "PASS"
                                   for n in r["failure_names"].split(";") if n.strip()}),
        }

    # paired A1 vs A2 on repairable units (A1 visible PASS + final FAIL)
    pairs = []
    b = c = 0
    for t in TASKS:
        for i in range(1, 6):
            if (t, i) not in a2:
                continue
            a1r = g[(t, "contract", i)]
            a2r = a2[(t, i)]
            x = a1r["final"] == "PASS"
            y = a2r["final"] == "PASS"
            if not x and y:
                b += 1
            elif x and not y:
                c += 1
            pairs.append({
                "task": t, "replicate": i,
                "A1_final": a1r["final"], "A2_final": a2r["final"],
                "A1_failure_names": a1r["failure_names"],
                "A2_failure_names": a2r["failure_names"],
                "changed": ("FAIL->PASS" if (not x and y) else
                            "PASS->FAIL" if (x and not y) else "unchanged"),
            })
    with (B / "pairs.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(pairs[0]))
        w.writeheader(); w.writerows(pairs)

    n_disc = b + c
    mcnemar_p = (binomtest(min(b, c), n_disc, 0.5).pvalue if n_disc else 1.0)
    # per-task McNemar
    per_task_m = {}
    for t in TASKS:
        bt = sum(1 for p in pairs if p["task"] == t and p["changed"] == "FAIL->PASS")
        ct = sum(1 for p in pairs if p["task"] == t and p["changed"] == "PASS->FAIL")
        nd = bt + ct
        per_task_m[t] = {"b": bt, "c": ct,
                         "p_two_sided": (binomtest(min(bt, ct), nd, 0.5).pvalue if nd else 1.0)}
    stats["repair"] = {
        "repairable_units": len(pairs), "b_FAIL_to_PASS": b, "c_PASS_to_FAIL": c,
        "mcnemar_exact_p_two_sided": mcnemar_p,
        "mcnemar_one_sided": (binomtest(b, n_disc, 0.5, alternative="greater").pvalue if n_disc else 1.0),
        "per_task": per_task_m,
    }

    # totals (descriptive only, not pooled inference)
    stats["totals_descriptive"] = {
        "A0_pass": sum(stats["tasks"][t]["A0_pass"] for t in TASKS),
        "A1_pass": sum(stats["tasks"][t]["A1_pass"] for t in TASKS),
        "A2_pass": sum(stats["tasks"][t]["A2_pass"] for t in TASKS),
        "n_units_per_arm": 20,
    }

    (B / "stats.json").write_text(json.dumps(stats, indent=2, ensure_ascii=False) + "\n")

    # console summary
    print(f"{'task':<6}{'A0':<6}{'A1':<6}{'A2':<6}{'fisher_p':<12}{'A1 Wilson95'}")
    for t in TASKS:
        s = stats["tasks"][t]
        lo, hi = s["A1_wilson95"]
        print(f"{t:<6}{s['A0_pass']}/5   {s['A1_pass']}/5   {s['A2_pass']}/5   "
              f"{s['fisher_p_two_sided']:<12.4f}[{lo:.2f},{hi:.2f}]")
    print("totals:", stats["totals_descriptive"])
    print("repair: b=%d c=%d McNemar two-sided p=%.4f one-sided p=%.4f"
          % (b, c, mcnemar_p, stats["repair"]["mcnemar_one_sided"]))
    print("per-task McNemar:", per_task_m)


if __name__ == "__main__":
    main()