#!/usr/bin/env python3
"""Step 4 analysis for the contract-effect batch.

Reads results_A0_A1.csv and results_A2.csv, builds the per-unit combined table,
then estimates:
  - per-task A0 vs A1 Fisher exact tests;
  - cross-task mixed-effects logistic with a task random intercept (custom
    Gauss-Hermite marginal likelihood, since statsmodels is unavailable);
  - exact McNemar for A1 vs A2 (paired artifacts);
  - Wilson CIs and failure-family frequencies.

Writes results_combined.csv, analysis.json, SUMMARY.md.
"""
from __future__ import annotations

import csv
import json
import math
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np
from scipy.optimize import minimize
from scipy.stats import binomtest, fisher_exact
from numpy.polynomial.hermite_e import hermegauss

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_gpt61sol_r01"
TASKS = ["allocator", "syscall", "concurrency", "capability"]
ARMS = ["baseline", "contract", "contract+repair"]


def read_csv(path: Path) -> list[dict]:
    with path.open(newline="") as fh:
        return list(csv.DictReader(fh))


def wilson(k: int, n: int, z: float = 1.959963984540054):
    if n == 0:
        return (0.0, 0.0)
    p = k / n
    denom = 1 + z * z / n
    centre = (p + z * z / (2 * n)) / denom
    half = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / denom
    return (max(0.0, centre - half), min(1.0, centre + half))


def haldane_or(a: int, b: int, c: int, d: int) -> float:
    # odds ratio with 0.5 correction for zero cells
    return ((a + 0.5) * (d + 0.5)) / ((b + 0.5) * (c + 0.5))


def safe_exp(x: float):
    try:
        return math.exp(x)
    except OverflowError:
        return float("inf")


def fit_mixed_logistic(records: list[dict]) -> dict:
    """Random-intercept logistic: y ~ arm + (1 | task), 4 task groups.

    Marginal likelihood via 40-point Gauss-Hermite quadrature.  Returns beta,
    OR, Wald CI, random-intercept SD and the negative log-likelihood.
    """
    groups = []
    for task in TASKS:
        ys = np.array([1.0 if r["pass"] else 0.0 for r in records if r["task"] == task])
        arms = np.array([1.0 if r["arm"] == "contract" else 0.0
                         for r in records if r["task"] == task])
        groups.append((ys, arms))
    xq, wq = hermegauss(40)
    xq = xq * np.sqrt(2.0)

    def nll(params):
        b0, b1, log_sigma = params
        sigma = math.exp(log_sigma)
        total = 0.0
        for ys, arms in groups:
            eta = b0 + b1 * arms[:, None] + sigma * xq[None, :]
            p = 1.0 / (1.0 + np.exp(-eta))
            p = np.clip(p, 1e-12, 1 - 1e-12)
            loglik = np.sum(ys[:, None] * np.log(p) + (1 - ys[:, None]) * np.log(1 - p), axis=0)
            mx = np.max(loglik)
            total += mx + math.log(np.sum(wq * np.exp(loglik - mx))) - 0.5 * math.log(math.pi)
        return -total

    best = None
    for b0 in (-2.0, -0.5, 0.5, 2.0):
        for b1 in (-1.0, 0.0, 1.0, 2.0):
            for ls in (math.log(0.5), math.log(1.0), math.log(2.0)):
                res = minimize(nll, [b0, b1, ls], method="Nelder-Mead",
                               options={"maxiter": 5000, "xatol": 1e-8, "fatol": 1e-10})
                if best is None or res.fun < best.fun:
                    best = res
    res = minimize(nll, best.x, method="BFGS", options={"maxiter": 5000})
    if res.fun <= best.fun:
        best = res
    b0, b1, ls = best.x
    sigma = math.exp(ls)

    # numerical Hessian for Wald SE
    h = 1e-4
    H = np.zeros((3, 3))
    for i in range(3):
        for j in range(3):
            ei = np.zeros(3); ej = np.zeros(3)
            ei[i] = h; ej[j] = h
            H[i, j] = (nll(best.x + ei + ej) - nll(best.x + ei - ej)
                       - nll(best.x - ei + ej) + nll(best.x - ei - ej)) / (4 * h * h)
    try:
        cov = np.linalg.inv(H)
        se = np.sqrt(np.maximum(np.diag(cov), 0.0))
    except np.linalg.LinAlgError:
        cov = np.linalg.pinv(H)
        se = np.sqrt(np.maximum(np.diag(cov), 0.0))
    orv = safe_exp(b1)
    ci = (safe_exp(b1 - 1.959963984540054 * se[1]),
          safe_exp(b1 + 1.959963984540054 * se[1]))
    return {
        "beta0": float(b0), "beta_arm": float(b1), "or": float(orv),
        "or_ci95": [float(ci[0]), float(ci[1])],
        "se_arm": float(se[1]), "sigma_task": float(sigma),
        "sigma_task_ci95": [float(safe_exp(ls - 1.96 * se[2])),
                            float(safe_exp(ls + 1.96 * se[2]))] if se[2] > 0 else None,
        "nll": float(best.fun), "n": len(records),
        "separation_limited": bool(abs(b1) > 8 or not math.isfinite(orv)
                                   or se[1] > 5 or ci[1] > 1000),
        "method": "Gauss-Hermite (40 pt) random-intercept logistic; statsmodels unavailable",
    }


def fit_fixed_logistic(records: list[dict]) -> dict:
    """Task fixed-effects logistic, for sensitivity only (naive SE)."""
    X = []
    y = []
    for r in records:
        row = [1.0, 1.0 if r["arm"] == "contract" else 0.0]
        row += [1.0 if r["task"] == t else 0.0 for t in TASKS[:-1]]
        X.append(row)
        y.append(1.0 if r["pass"] else 0.0)
    X = np.array(X); y = np.array(y)

    def nll(beta):
        eta = X @ beta
        p = 1 / (1 + np.exp(-eta))
        p = np.clip(p, 1e-12, 1 - 1e-12)
        return -np.sum(y * np.log(p) + (1 - y) * np.log(1 - p))

    best = None
    for start in (np.zeros(X.shape[1]), np.array([0.0, 1.0] + [0.0] * (X.shape[1] - 2))):
        res = minimize(nll, start, method="BFGS", options={"maxiter": 5000})
        if best is None or res.fun < best.fun:
            best = res
    beta = best.x
    h = 1e-4
    H = np.zeros((len(beta), len(beta)))
    for i in range(len(beta)):
        for j in range(len(beta)):
            ei = np.zeros(len(beta)); ej = np.zeros(len(beta))
            ei[i] = h; ej[j] = h
            H[i, j] = (nll(beta + ei + ej) - nll(beta + ei - ej)
                       - nll(beta - ei + ej) + nll(beta - ei - ej)) / (4 * h * h)
    try:
        se = np.sqrt(np.maximum(np.diag(np.linalg.inv(H)), 0.0))
    except np.linalg.LinAlgError:
        se = np.full(len(beta), float("nan"))
    b1, s1 = beta[1], se[1]
    separation = bool((s1 != s1) or s1 > 5 or abs(b1) > 8)
    return {
        "beta_arm": float(b1), "se_arm": float(s1),
        "or": None if separation else float(safe_exp(b1)),
        "or_ci95": None if separation else [
            float(safe_exp(b1 - 1.96 * s1)), float(safe_exp(b1 + 1.96 * s1))
        ],
        "separation": separation,
        "note": "task fixed effects; naive SE, ignores within-task clustering"
                + ("; complete separation, OR not reported" if separation else ""),
    }


def json_safe(obj):
    if isinstance(obj, float):
        return obj if math.isfinite(obj) else None
    if isinstance(obj, dict):
        return {k: json_safe(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [json_safe(v) for v in obj]
    return obj


def main() -> int:
    a01 = read_csv(BATCH / "results_A0_A1.csv")
    a2_path = BATCH / "results_A2.csv"
    a2 = read_csv(a2_path) if a2_path.exists() else []
    repair_meta = {}
    rp = BATCH / "repair_units.json"
    if rp.exists():
        for u in json.loads(rp.read_text()):
            repair_meta[(u["task"], int(u["replicate"]))] = u

    by = {(r["task"], int(r["replicate"]), r["arm"]): r for r in a01}
    by2 = {(r["task"], int(r["replicate"])): r for r in a2}

    # combined per-unit table: A0, A1, A2 (A2 = unchanged A1 pass or repaired result)
    combined = []
    for task in TASKS:
        for rep in range(1, 6):
            r0 = by.get((task, rep, "baseline"))
            r1 = by.get((task, rep, "contract"))
            r2 = by2.get((task, rep))
            combined.append({
                "task": task, "replicate": rep, "arm": "baseline",
                "source": r0.get("source", "") if r0 else "",
                "gen_model": r0.get("gen_model", "") if r0 else "",
                "status": (r0.get("final_status") or r0.get("final")) if r0 else "missing",
                "pass": bool(r0 and (r0.get("final_status") or r0.get("final")) == "PASS"),
                "sha256": r0["artifact_sha256"] if r0 else "",
                "hidden_fails": r0["hidden_fails"] if r0 else "",
                "probe_fails": r0["probe_fails"] if r0 else "",
                "seeds_clean": r0["seeds_clean"] if r0 else "",
                "asan": r0["asan"] if r0 else "",
                "repaired": False, "repair_note": "",
            })
            combined.append({
                "task": task, "replicate": rep, "arm": "contract",
                "source": r1.get("source", "") if r1 else "",
                "gen_model": r1.get("gen_model", "") if r1 else "",
                "status": (r1.get("final_status") or r1.get("final")) if r1 else "missing",
                "pass": bool(r1 and (r1.get("final_status") or r1.get("final")) == "PASS"),
                "sha256": r1["artifact_sha256"] if r1 else "",
                "hidden_fails": r1["hidden_fails"] if r1 else "",
                "probe_fails": r1["probe_fails"] if r1 else "",
                "seeds_clean": r1["seeds_clean"] if r1 else "",
                "asan": r1["asan"] if r1 else "",
                "repaired": False, "repair_note": "A2 repaired this unit" if r2 else "",
            })
            if r2:
                status2 = r2.get("final_status") or r2.get("final")
                repaired = True
            elif r1 and (r1.get("final_status") or r1.get("final")) == "PASS":
                status2 = "PASS"
                repaired = False
            else:
                status2 = (r1.get("final_status") or r1.get("final")) if r1 else "missing"
                repaired = False
            combined.append({
                "task": task, "replicate": rep, "arm": "contract+repair",
                "source": r1.get("source", "") if r1 else "",
                "gen_model": "openai/gpt-6.1-sol$enabled" if r2 else (r1.get("gen_model", "") if r1 else ""),
                "status": status2, "pass": status2 == "PASS",
                "sha256": r2["artifact_sha256"] if r2 else (r1["artifact_sha256"] if r1 else ""),
                "hidden_fails": r2["hidden_fails"] if r2 else (r1["hidden_fails"] if r1 else ""),
                "probe_fails": r2["probe_fails"] if r2 else (r1["probe_fails"] if r1 else ""),
                "seeds_clean": r2["seeds_clean"] if r2 else (r1["seeds_clean"] if r1 else ""),
                "asan": r2["asan"] if r2 else (r1["asan"] if r1 else ""),
                "repaired": repaired,
                "repair_note": ("A2 repaired" if repaired else
                                "no repair needed (A1 PASS)" if status2 == "PASS" else
                                "no repair (A1 not repairable)"),
            })

    with (BATCH / "results_combined.csv").open("w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=list(combined[0]))
        w.writeheader(); w.writerows(combined)

    counts = {task: {arm: 0 for arm in ARMS} for task in TASKS}
    for r in combined:
        if r["pass"]:
            counts[r["task"]][r["arm"]] += 1

    # A0 vs A1 per-task Fisher
    fisher_rows = []
    for task in TASKS:
        a1 = counts[task]["contract"]; a0 = counts[task]["baseline"]
        table = [[a1, 5 - a1], [a0, 5 - a0]]
        odds, p = fisher_exact(table, alternative="two-sided")
        rd = a1 / 5 - a0 / 5
        fisher_rows.append({
            "task": task, "A0_pass": a0, "A1_pass": a1,
            "risk_difference": rd,
            "odds_ratio": None if math.isinf(odds) else odds,
            "odds_ratio_haldane": haldane_or(a1, 5 - a1, a0, 5 - a0),
            "fisher_p": float(p),
            "A0_ci95": wilson(a0, 5), "A1_ci95": wilson(a1, 5),
        })
    pooled_table = [[sum(counts[t]["contract"] for t in TASKS),
                     sum(5 - counts[t]["contract"] for t in TASKS)],
                    [sum(counts[t]["baseline"] for t in TASKS),
                     sum(5 - counts[t]["baseline"] for t in TASKS)]]
    pooled_or, pooled_p = fisher_exact(pooled_table, alternative="two-sided")
    pooled = {
        "A0_pass": sum(counts[t]["baseline"] for t in TASKS),
        "A1_pass": sum(counts[t]["contract"] for t in TASKS),
        "n": 20, "odds_ratio": float(pooled_or), "fisher_p": float(pooled_p),
        "note": "pooled across tasks; ignores task clustering, descriptive only",
    }

    recs = [{"task": r["task"], "arm": r["arm"], "pass": r["pass"]}
            for r in combined if r["arm"] in ("baseline", "contract")]
    mixed = fit_mixed_logistic(recs)
    fixed = fit_fixed_logistic(recs)

    # A1 vs A2 McNemar (paired, all 5 reps; unchanged passes are concordant)
    b = c = 0
    mcnemar_rows = []
    for task in TASKS:
        bt = ct = 0
        for rep in range(1, 6):
            p1 = any(r["task"] == task and r["replicate"] == rep and r["arm"] == "contract"
                     and r["pass"] for r in combined)
            p2 = any(r["task"] == task and r["replicate"] == rep and r["arm"] == "contract+repair"
                     and r["pass"] for r in combined)
            if p1 and not p2:
                ct += 1
            if not p1 and p2:
                bt += 1
        b += bt; c += ct
        mcnemar_rows.append({"task": task, "A1_fail_A2_pass": bt, "A1_pass_A2_fail": ct,
                             "p": float(binomtest(bt, bt + ct, 0.5).pvalue) if bt + ct else 1.0})
    mcnemar = {
        "b_A1fail_A2pass": b, "c_A1pass_A2fail": c,
        "p_exact": float(binomtest(b, b + c, 0.5).pvalue) if b + c else 1.0,
        "repaired_units": len(repair_meta),
        "repair_success": sum(1 for (t, rep) in repair_meta
                              if any(r["task"] == t and r["replicate"] == rep
                                     and r["arm"] == "contract+repair" and r["pass"]
                                     for r in combined)),
        "per_task": mcnemar_rows,
    }

    # failure families
    fam = {"baseline": Counter(), "contract": Counter(), "contract+repair": Counter()}
    for r in combined:
        for name in [x for x in r["hidden_fails"].split(";") if x]:
            fam[r["arm"]][f"hidden:{name}"] += 1
        for name in [x for x in r["probe_fails"].split(";") if x]:
            fam[r["arm"]][f"probe:{name}"] += 1

    result = {
        "batch_id": BATCH.name,
        "model": "openai/gpt-6.1-sol$enabled (40 units; 3 cells regenerated 2026-11-17 to replace the former gpt-6-astra reuses)",
        "level": "enabled",
        "single_model_caveat": "single-model panel (gpt-6.1-sol$enabled) since 2026-11-17; the 3 earlier astra-reused cells were regenerated with the same model/prompts and their originals archived; no extrapolation beyond this model",
        "counts": counts,
        "fisher_A0_vs_A1": fisher_rows,
        "pooled_A0_vs_A1": pooled,
        "mixed_logistic": mixed,
        "fixed_logistic_sensitivity": fixed,
        "mcnemar_A1_vs_A2": mcnemar,
        "failure_families": {k: dict(v) for k, v in fam.items()},
        "notes": [
            "A0/A1 are independent contexts; Fisher per task is the primary exact test.",
            "The mixed model has only 4 task groups; its variance estimate is unstable and exploratory.",
            "A2 = A1 PASS units left unchanged + repaired A1 FAIL units; A2 is a pipeline, not a randomized arm.",
            "Probe check names are suite-specific; probe:prerequisite_failures is the capability suite's g_bad count.",
        ],
    }
    (BATCH / "analysis.json").write_text(
        json.dumps(json_safe(result), indent=2, ensure_ascii=False) + "\n")

    lines = ["# 契约有效性实验：汇总（单一模型面板 gpt-6.1-sol$enabled，40 单元）", "",
             "全部 40 个单元均由 openai/gpt-6.1-sol$enabled 生成；2026-11-17 把早期复用的 3 个\n"
             "gpt-6-astra 单元（T1 baseline r1、T1 contract r1、T3 baseline r1）用同一模型、同一\n"
             "提示词/输入重新生成并覆写，原 astra 产物归档于 archive_astra_replaced_20261117/。\n"
             "A0/A1 为独立上下文（每格 5 个）；A2 只修 A1 隐藏闸门失败（本批 A1 20/20，无修复单元）。", "",
             "## 每任务 × 臂 PASS 数（n=5）", "",
             "| task | A0 baseline | A1 contract | A2 contract+repair |", "|---|---|---|---|"]
    for task in TASKS:
        lines.append(f"| {task} | {counts[task]['baseline']}/5 | {counts[task]['contract']}/5 | "
                     f"{counts[task]['contract+repair']}/5 |")
    lines += ["| **合计** | "
              f"**{sum(counts[t]['baseline'] for t in TASKS)}/20** | "
              f"**{sum(counts[t]['contract'] for t in TASKS)}/20** | "
              f"**{sum(counts[t]['contract+repair'] for t in TASKS)}/20** |", "",
              "## A0 vs A1（独立重复）", "",
              "| task | A0 | A1 | risk diff | Fisher p | OR (Haldane) |",
              "|---|---|---|---|---|---|"]
    for row in fisher_rows:
        lines.append(f"| {row['task']} | {row['A0_pass']}/5 | {row['A1_pass']}/5 | "
                     f"{row['risk_difference']:+.2f} | {row['fisher_p']:.4g} | "
                     f"{row['odds_ratio_haldane']:.2f} |")
    if mixed.get("separation_limited"):
        mixed_or = "完全分离，不具解释性"
        mixed_ci = "完全分离"
    else:
        mixed_or = f"{mixed['or']:.2f}" if mixed["or"] is not None else "not finite"
        if mixed["or_ci95"] and all(v is not None for v in mixed["or_ci95"]):
            mixed_ci = f"{mixed['or_ci95'][0]:.2f}–{mixed['or_ci95'][1]:.2f}"
        else:
            mixed_ci = "not finite"
    if fixed["or"] is not None and fixed["or_ci95"]:
        fixed_line = (f"固定效应敏感性：OR={fixed['or']:.2f}（95% CI "
                      f"{fixed['or_ci95'][0]:.2f}–{fixed['or_ci95'][1]:.2f}；naive SE，忽略聚类）。")
    else:
        fixed_line = "固定效应敏感性：完全分离，OR 不可解释，未报告（naive SE，忽略聚类）。"
    lines += ["", f"合并（描述性）：A0 {pooled['A0_pass']}/20 vs A1 {pooled['A1_pass']}/20，"
              f"Fisher p={pooled['fisher_p']:.4g}，OR={pooled['odds_ratio']:.2f}。", "",
              f"随机截距 logistic：β_arm={mixed['beta_arm']:.3f}（SE {mixed['se_arm']:.3f}），"
              f"OR={mixed_or}（95% CI {mixed_ci}），"
              f"任务随机截距 SD={mixed['sigma_task']:.2f}；n={mixed['n']}，4 个任务组。"
              + (" 该估计接近分离，区间极宽，只作方向性参考。" if mixed.get("separation_limited") else ""), "",
              fixed_line, "",
              "## A1 vs A2（同一产物修复前后）", "",
              f"- 进入修复：{mcnemar['repaired_units']} 个；修复后通过：{mcnemar['repair_success']} 个。",
              f"- McNemar：b(A1 fail→A2 pass)={mcnemar['b_A1fail_A2pass']}，"
              f"c(A1 pass→A2 fail)={mcnemar['c_A1pass_A2fail']}，"
              f"exact p={mcnemar['p_exact']:.4g}。", "",
              "## 失败族（单元计数）", ""]
    for arm in ARMS:
        items = fam[arm].most_common()
        lines.append(f"- {arm}: " + (", ".join(f"`{k}`×{v}" for k, v in items) if items else "无"))
    lines += ["", "## 限制", "",
              "- 单模型；每格 n=5；Fisher 与 McNemar 为 exact，mixed model 只有 4 个任务组，方差估计不稳定。",
              "- 多重比较未校正，所有 p 值标注为探索性。",
              "- A2 是“契约臂 + 修复”的流水线，不是随机化臂；修复成功率需与 A1 配对解读。",
              "- 契约与隐藏套件由既有工作验证；本批未重新做契约公平性审计。"]
    (BATCH / "SUMMARY.md").write_text("\n".join(lines) + "\n")
    print(f"wrote {BATCH / 'results_combined.csv'}")
    print(f"wrote {BATCH / 'analysis.json'}")
    print(f"wrote {BATCH / 'SUMMARY.md'}")
    print("counts:", counts)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
