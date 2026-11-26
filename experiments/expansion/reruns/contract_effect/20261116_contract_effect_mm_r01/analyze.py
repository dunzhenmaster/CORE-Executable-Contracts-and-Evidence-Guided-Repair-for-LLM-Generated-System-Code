#!/usr/bin/env python3
"""Analyse the MiniMax-M3.1-Flash contract-effect batch: A0 vs A1 vs A2.

Outputs:
  results.csv      one row per (task, arm, replicate) for A0/A1/A2
  analysis.json    all computed statistics
  analysis.md      human-readable tables for REPORT.md

Statistics:
  - per-task 2x2 Fisher exact tests (A0 vs A1, independent replicates)
  - risk difference with Newcombe 95% CI
  - cross-task random-intercept logistic via Gauss-Hermite marginal likelihood
    (logit p = alpha + beta*arm + u_task, u_task ~ N(0, sigma^2))
  - task-fixed-effects logistic as sensitivity analysis
  - exact McNemar for A1 vs A2 (paired same artifacts)
"""

from __future__ import annotations

import csv
import json
import math
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np
from scipy.optimize import minimize
from scipy.special import expit, logsumexp
from scipy.stats import binomtest, fisher_exact

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01"
TASKS = ["T1", "T3", "T4", "T6"]
ARMS = ["baseline", "contract", "contract+repair"]
Z = 1.959963984540054


def load(path: Path) -> list[dict]:
    with path.open(newline="") as fh:
        return list(csv.DictReader(fh))


def wilson(k: int, n: int) -> tuple[float, float]:
    if n == 0:
        return (float("nan"), float("nan"))
    p = k / n
    denom = 1 + Z * Z / n
    centre = (p + Z * Z / (2 * n)) / denom
    half = Z * math.sqrt(p * (1 - p) / n + Z * Z / (4 * n * n)) / denom
    return (max(0.0, centre - half), min(1.0, centre + half))


def newcombe(k1: int, n1: int, k2: int, n2: int) -> tuple[float, float, float]:
    p1, p2 = k1 / n1, k2 / n2
    l1, u1 = wilson(k1, n1)
    l2, u2 = wilson(k2, n2)
    d = p1 - p2
    lo = d - math.sqrt((p1 - l1) ** 2 + (u2 - p2) ** 2)
    hi = d + math.sqrt((u1 - p1) ** 2 + (p2 - l2) ** 2)
    return (d, lo, hi)


def gh_loglik(params: np.ndarray, y: np.ndarray, arm: np.ndarray,
              groups: list[np.ndarray], k: int = 20) -> float:
    alpha, beta, log_sigma = params
    sigma = math.exp(log_sigma)
    nodes, weights = np.polynomial.hermite.hermgauss(k)
    total = 0.0
    for idx in groups:
        eta0 = alpha + beta * arm[idx]
        ll = []
        for z, w in zip(nodes, weights):
            eta = eta0 + sigma * z
            p = expit(eta)
            p = np.clip(p, 1e-12, 1 - 1e-12)
            ll.append(math.log(w / math.sqrt(math.pi)) +
                      float(np.sum(y[idx] * np.log(p) + (1 - y[idx]) * np.log(1 - p))))
        total += float(logsumexp(ll))
    return total


def fit_glmm(y: np.ndarray, arm: np.ndarray, task_idx: np.ndarray, ntask: int):
    groups = [np.where(task_idx == j)[0] for j in range(ntask)]
    best = None
    starts = [np.array([0.0, 1.0, 0.0]), np.array([-1.0, 2.0, -1.0]),
              np.array([1.0, 0.0, -2.0])]
    for x0 in starts:
        res = minimize(lambda p: -gh_loglik(p, y, arm, groups),
                       x0, method="L-BFGS-B",
                       bounds=[(-15, 15), (-30, 30), (-8, 3)],
                       options={"maxiter": 2000, "ftol": 1e-12})
        if best is None or res.fun < best.fun:
            best = res
    params = best.x
    # numerical Hessian of the negative log-likelihood
    h = 1e-4
    H = np.zeros((3, 3))
    f0 = -gh_loglik(params, y, arm, groups)
    for i in range(3):
        for j in range(i, 3):
            ei = np.zeros(3); ej = np.zeros(3)
            ei[i] = h; ej[j] = h
            fpp = -gh_loglik(params + ei + ej, y, arm, groups)
            fpm = -gh_loglik(params + ei - ej, y, arm, groups)
            fmp = -gh_loglik(params - ei + ej, y, arm, groups)
            fmm = -gh_loglik(params - ei - ej, y, arm, groups)
            H[i, j] = H[j, i] = (fpp - fpm - fmp + fmm) / (4 * h * h)
    try:
        cov = np.linalg.inv(H)
        se = np.sqrt(np.diag(cov))
    except np.linalg.LinAlgError:
        se = np.full(3, float("nan"))
    beta = float(params[1])
    or_hat = math.exp(beta)
    lo = math.exp(beta - Z * se[1]) if math.isfinite(se[1]) else float("nan")
    hi = math.exp(beta + Z * se[1]) if math.isfinite(se[1]) else float("nan")
    at_bound = abs(beta) > 25 or not math.isfinite(se[1])
    return {
        "alpha": float(params[0]), "beta": beta, "log_sigma": float(params[2]),
        "sigma": float(math.exp(params[2])), "se_beta": float(se[1]),
        "OR": or_hat, "OR_95CI": [lo, hi], "neg_loglik": float(best.fun),
        "converged": bool(best.success), "separation_or_bound": bool(at_bound),
    }


def fit_fixed(y: np.ndarray, arm: np.ndarray, task_idx: np.ndarray, ntask: int):
    # design: intercept, task dummies 1..ntask-1, arm
    X = np.zeros((len(y), ntask + 1))
    X[:, 0] = 1.0
    for j in range(1, ntask):
        X[:, j] = (task_idx == j).astype(float)
    X[:, ntask] = arm

    def nll(b):
        eta = X @ b
        p = np.clip(expit(eta), 1e-12, 1 - 1e-12)
        return -float(np.sum(y * np.log(p) + (1 - y) * np.log(1 - p)))

    res = minimize(nll, np.zeros(ntask + 1), method="L-BFGS-B",
                   bounds=[(-20, 20)] * (ntask + 1),
                   options={"maxiter": 5000, "ftol": 1e-12})
    b = res.x
    # numerical Hessian for the arm coefficient
    h = 1e-4
    def f(x):
        return nll(x)
    e = np.zeros_like(b); e[-1] = h
    H = (f(b + e) - 2 * f(b) + f(b - e)) / (h * h)
    se = math.sqrt(1 / H) if H > 0 else float("nan")
    beta = float(b[-1])
    return {
        "beta": beta, "se_beta": se,
        "OR": math.exp(beta),
        "OR_95CI": [math.exp(beta - Z * se), math.exp(beta + Z * se)] if math.isfinite(se) else [float("nan")] * 2,
        "converged": bool(res.success), "neg_loglik": float(res.fun),
    }


def main() -> int:
    gen = load(BATCH / "results_generation.csv")
    rep_path = BATCH / "results_repair.csv"
    rep = load(rep_path) if rep_path.is_file() else []
    rep_by_key = {(r["task"], int(r["replicate"])): r for r in rep}

    # combined results
    combined: list[dict] = []
    for r in gen:
        combined.append({
            "model": r["model"], "task": r["task"], "arm": r["arm"],
            "replicate": r["replicate"], "attempt": r["attempt"],
            "artifact_path": r["artifact_path"], "artifact_sha256": r["artifact_sha256"],
            "visible": r["visible"], "hidden": r["hidden"],
            "seeds_clean": r["seeds_clean"], "probe": r["probe"], "asan": r["asan"],
            "final": r["final"], "failure_names": r["failure_names"],
            "repair_status": "n/a", "note": r["note"],
        })
    for r in gen:
        if r["arm"] != "contract":
            continue
        key = (r["task"], int(r["replicate"]))
        a2 = rep_by_key.get(key)
        if r["final"] == "PASS":
            combined.append({
                **{k: r[k] for k in ("model", "task", "replicate", "visible",
                                     "hidden", "seeds_clean", "probe", "asan",
                                     "failure_names")},
                "arm": "contract+repair", "attempt": "not-needed",
                "artifact_path": r["artifact_path"], "artifact_sha256": r["artifact_sha256"],
                "final": "PASS", "repair_status": "not_needed", "note": "A1 already passed; untouched",
            })
        elif r["visible"] != "PASS":
            combined.append({
                **{k: r[k] for k in ("model", "task", "replicate", "visible",
                                     "hidden", "seeds_clean", "probe", "asan",
                                     "failure_names")},
                "arm": "contract+repair", "attempt": "not-applicable",
                "artifact_path": r["artifact_path"], "artifact_sha256": r["artifact_sha256"],
                "final": "FAIL", "repair_status": "not_applicable",
                "note": "A1 visible-fail; repair arm only accepts visible-pass artifacts",
            })
        elif a2 is not None:
            combined.append({
                **{k: a2[k] for k in ("model", "task", "visible", "hidden",
                                      "seeds_clean", "probe", "asan", "failure_names")},
                "arm": "contract+repair", "replicate": a2["replicate"],
                "attempt": a2["attempt"], "artifact_path": a2["artifact_path"],
                "artifact_sha256": a2["artifact_sha256"], "final": a2["final"],
                "repair_status": "root_cause_fix" if a2["final"] == "PASS" else "no_fix",
                "note": a2["note"],
            })
        else:
            combined.append({
                **{k: r[k] for k in ("model", "task", "replicate", "visible",
                                     "hidden", "seeds_clean", "probe", "asan",
                                     "failure_names")},
                "arm": "contract+repair", "attempt": "missing",
                "artifact_path": "", "artifact_sha256": "",
                "final": "missing", "repair_status": "missing",
                "note": "A1 gate failed but no repair row was produced",
            })

    fields = ["model", "task", "arm", "replicate", "attempt", "artifact_path",
              "artifact_sha256", "visible", "hidden", "seeds_clean", "probe",
              "asan", "final", "failure_names", "repair_status", "note"]
    with (BATCH / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, restval="")
        w.writeheader()
        w.writerows(combined)

    # per-task counts
    counts = {}
    for task in TASKS:
        counts[task] = {}
        for arm in ARMS:
            rows = [r for r in combined if r["task"] == task and r["arm"] == arm]
            valid = [r for r in rows if r["final"] != "missing"]
            passed = sum(1 for r in valid if r["final"] == "PASS")
            counts[task][arm] = {
                "pass": passed, "valid": len(valid), "missing": len(rows) - len(valid),
                "ratio": f"{passed}/{len(valid)}",
            }

    # A0 vs A1 per task
    a0a1 = {}
    for task in TASKS:
        b = counts[task]["baseline"]["pass"]; nb = counts[task]["baseline"]["valid"]
        c = counts[task]["contract"]["pass"]; nc = counts[task]["contract"]["valid"]
        table = [[c, nc - c], [b, nb - b]]
        try:
            odds, p = fisher_exact(table)
        except Exception:
            odds, p = float("nan"), float("nan")
        d, lo, hi = newcombe(c, nc, b, nb)
        a0a1[task] = {
            "baseline_pass": b, "contract_pass": c, "n": [nb, nc],
            "fisher_odds_ratio": float(odds), "fisher_p": float(p),
            "risk_difference": d, "rd_95CI": [lo, hi],
        }

    # GLMM over unit-level A0/A1 rows
    y, arm, tidx = [], [], []
    for r in combined:
        if r["arm"] not in ("baseline", "contract") or r["final"] == "missing":
            continue
        y.append(1.0 if r["final"] == "PASS" else 0.0)
        arm.append(1.0 if r["arm"] == "contract" else 0.0)
        tidx.append(TASKS.index(r["task"]))
    y = np.array(y); arm = np.array(arm); tidx = np.array(tidx, dtype=int)
    glmm = fit_glmm(y, arm, tidx, len(TASKS))
    fixed = fit_fixed(y, arm, tidx, len(TASKS))

    # A1 vs A2 paired
    pairs = []
    for task in TASKS:
        a1 = {int(r["replicate"]): r for r in combined
              if r["task"] == task and r["arm"] == "contract"}
        a2 = {int(r["replicate"]): r for r in combined
              if r["task"] == task and r["arm"] == "contract+repair"}
        for rep in sorted(a1):
            if a1[rep]["final"] == "missing":
                continue
            pairs.append({
                "task": task, "replicate": rep,
                "a1": a1[rep]["final"],
                "a2": a2.get(rep, {}).get("final", "missing"),
            })
    b = sum(1 for p in pairs if p["a1"] == "FAIL" and p["a2"] == "PASS")
    c = sum(1 for p in pairs if p["a1"] == "PASS" and p["a2"] == "FAIL")
    n_disc = b + c
    mcnemar_p = (binomtest(min(b, c), n_disc, 0.5).pvalue
                 if n_disc > 0 else 1.0)
    entering = [p for p in pairs if p["a1"] == "FAIL"]
    fixed_units = [p for p in entering if p["a2"] == "PASS"]

    # failure tallies
    tally: dict[str, dict[str, Counter]] = {}
    for task in TASKS:
        tally[task] = {}
        for arm in ARMS:
            cnt: Counter[str] = Counter()
            for r in combined:
                if r["task"] != task or r["arm"] != arm or r["final"] == "PASS":
                    continue
                for name in r["failure_names"].split(";"):
                    name = name.strip()
                    if name:
                        cnt[name] += 1
            tally[task][arm] = dict(cnt.most_common())

    analysis = {
        "batch_id": "20261116_contract_effect_mm_r01",
        "model": "MiniMax-M3.1-Flash",
        "counts": counts,
        "a0_vs_a1": a0a1,
        "glmm_random_intercept": glmm,
        "logistic_fixed_effects_sensitivity": fixed,
        "a1_vs_a2": {
            "pairs": pairs, "b_a1fail_a2pass": b, "c_a1pass_a2fail": c,
            "mcnemar_exact_p": float(mcnemar_p),
            "entering_repair": len(entering),
            "repair_success": len(fixed_units),
            "repair_success_rate": (len(fixed_units) / len(entering)) if entering else None,
        },
        "failure_tally": tally,
    }
    (BATCH / "analysis.json").write_text(json.dumps(analysis, indent=2, ensure_ascii=False) + "\n")

    # markdown
    lines = ["# MiniMax-M3.1-Flash 契约效应：分析表", ""]
    lines += ["## 每任务 × 每臂", "", "| 任务 | baseline | contract | contract+repair |", "|---|---:|---:|---:|"]
    for task in TASKS:
        cells = []
        for arm in ARMS:
            cc = counts[task][arm]
            cells.append(f"{cc['pass']}/{cc['valid']}" + (f" (missing {cc['missing']})" if cc["missing"] else ""))
        lines.append(f"| {task} | " + " | ".join(cells) + " |")
    lines += ["", "## A0 vs A1（独立重复，Fisher 精确检验；比例差为 contract − baseline）", "",
              "| 任务 | baseline | contract | 比例差 | 95% CI | Fisher p |", "|---|---:|---:|---:|---|---:|"]
    for task in TASKS:
        s = a0a1[task]
        lines.append(f"| {task} | {s['baseline_pass']}/{s['n'][0]} | {s['contract_pass']}/{s['n'][1]} | "
                     f"{s['risk_difference']:+.3f} | [{s['rd_95CI'][0]:+.3f}, {s['rd_95CI'][1]:+.3f}] | "
                     f"{s['fisher_p']:.4g} |")
    lines += ["", "## 跨任务随机截距 logistic（Gauss–Hermite）", "",
              f"- β(contract) = {glmm['beta']:.3f}，OR = {glmm['OR']:.3g}，"
              f"Wald 95% CI [{glmm['OR_95CI'][0]:.3g}, {glmm['OR_95CI'][1]:.3g}]",
              f"- σ_task = {glmm['sigma']:.3g}；separation/bound = {glmm['separation_or_bound']}",
              f"- 固定效应敏感性：β = {fixed['beta']:.3f}，OR = {fixed['OR']:.3g}，"
              f"95% CI [{fixed['OR_95CI'][0]:.3g}, {fixed['OR_95CI'][1]:.3g}]",
              "", "## A1 vs A2（同一产物配对）", "",
              f"- 进入修复：{len(entering)}；修复后通过：{len(fixed_units)}；"
              f"成功率：{analysis['a1_vs_a2']['repair_success_rate']}",
              f"- b (A1 fail → A2 pass) = {b}；c (A1 pass → A2 fail) = {c}；"
              f"精确 McNemar p = {mcnemar_p:.4g}",
              "", "## 失败项频次（仅失败单元）", ""]
    for task in TASKS:
        lines.append(f"### {task}")
        lines.append("")
        for arm in ARMS:
            if tally[task][arm]:
                lines.append(f"- {arm}: " + "; ".join(f"{k}×{v}" for k, v in tally[task][arm].items()))
        lines.append("")
    (BATCH / "analysis.md").write_text("\n".join(lines) + "\n")
    print("wrote results.csv, analysis.json, analysis.md")
    for task in TASKS:
        print(task, counts[task])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
