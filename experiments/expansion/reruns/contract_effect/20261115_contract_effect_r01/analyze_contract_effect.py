#!/usr/bin/env python3
"""Analyze the doubao contract-effect experiment.

A0 vs A1: independent cells -> per-task Fisher exact + risk difference/OR CIs,
plus a random-intercept logistic (task intercept) and a fixed-effects logistic
sensitivity. A1 vs A2: paired repair outcomes -> exact McNemar/sign test and
repair-success CI. All small-sample results are descriptive/exploratory.
"""

from __future__ import annotations

import csv
import json
import math
from collections import Counter, defaultdict
from pathlib import Path

import numpy as np
from scipy import optimize, stats
from scipy.special import expit

BATCH = Path(__file__).resolve().parent
RESULTS = BATCH / "results.csv"
REPAIR = BATCH / "results_repair.csv"
OUT = BATCH / "ANALYSIS.md"

TASKS = ["T1", "T3", "T4", "T6"]
EXISTING = {
    # task: (v4pro baseline, v4pro CORE r0, v4pro final, flash baseline, flash CORE r0, flash final)
    "T1": (0, 5, 5, 0, 3, 5),
    "T3": (0, 4, 5, 0, 5, 5),
    "T4": (0, 4, 5, 1, 0, 5),
    "T6": (2, 4, 5, 5, 4, 5),
}


def wilson(k: int, n: int, z: float = 1.96) -> tuple[float, float]:
    if n == 0:
        return 0.0, 1.0
    p = k / n
    den = 1 + z * z / n
    centre = (p + z * z / (2 * n)) / den
    half = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / den
    return max(0.0, centre - half), min(1.0, centre + half)


def newcombe_rd(x1: int, n1: int, x2: int, n2: int) -> tuple[float, float, float]:
    p1, p2 = x1 / n1, x2 / n2
    l1, u1 = wilson(x1, n1)
    l2, u2 = wilson(x2, n2)
    rd = p1 - p2
    lo = rd - math.sqrt((p1 - l1) ** 2 + (u2 - p2) ** 2)
    hi = rd + math.sqrt((u1 - p1) ** 2 + (p2 - l2) ** 2)
    return rd, max(-1.0, lo), min(1.0, hi)


def hahne_or(a: int, b: int, c: int, d: int) -> tuple[float, float, float]:
    """OR = (a/b)/(c/d) with a 0.5 correction; Woolf CI."""
    a_, b_, c_, d_ = a + 0.5, b + 0.5, c + 0.5, d + 0.5
    log_or = math.log((a_ * d_) / (b_ * c_))
    se = math.sqrt(1 / a_ + 1 / b_ + 1 / c_ + 1 / d_)
    return math.exp(log_or), math.exp(log_or - 1.96 * se), math.exp(log_or + 1.96 * se)


def mixed_logit(cells: list[tuple[int, int, int, int]]) -> dict[str, float]:
    """Random-intercept logistic on (y0,n0,y1,n1) per task.

    logit p_ia = b0 + b1*arm + u_task, u ~ N(0, sigma^2).
    Marginal likelihood by 30-node Gauss-Hermite quadrature.
    """
    nodes, weights = np.polynomial.hermite.hermgauss(30)
    comb = math.comb

    def nll(theta: np.ndarray) -> float:
        b0, b1, log_sigma = theta
        sigma = math.exp(log_sigma)
        u = math.sqrt(2.0) * sigma * nodes
        total = 0.0
        for y0, n0, y1, n1 in cells:
            p0 = expit(b0 + u)
            p1 = expit(b0 + b1 + u)
            lik = (comb(n0, y0) * p0 ** y0 * (1 - p0) ** (n0 - y0)
                   * comb(n1, y1) * p1 ** y1 * (1 - p1) ** (n1 - y1))
            total += math.log(float(np.sum(weights * lik / math.sqrt(math.pi))) + 1e-300)
        return -total

    start = np.array([0.0, 0.0, math.log(0.5)])
    r1 = optimize.minimize(nll, start, method="Nelder-Mead",
                           options={"maxiter": 20000, "xatol": 1e-9, "fatol": 1e-10})
    r2 = optimize.minimize(nll, r1.x, method="BFGS")
    x = r2.x
    eps = 1e-4
    H = np.zeros((3, 3))
    f0 = nll(x)
    for i in range(3):
        for j in range(3):
            xi = x.copy(); xi[i] += eps
            xj = x.copy(); xj[j] += eps
            xij = x.copy(); xij[i] += eps; xij[j] += eps
            H[i, j] = (nll(xij) - nll(xi) - nll(xj) + f0) / (eps * eps)
    try:
        se = np.sqrt(np.diag(np.linalg.inv(H)))
    except np.linalg.LinAlgError:
        se = np.full(3, float("nan"))
    b1, sb1 = float(x[1]), float(se[1])
    return {
        "b0": float(x[0]), "b1": b1, "sigma": math.exp(float(x[2])),
        "or": math.exp(b1), "lo": math.exp(b1 - 1.96 * sb1),
        "hi": math.exp(b1 + 1.96 * sb1), "se": sb1,
    }


def fixed_logit(cells: list[tuple[int, int, int, int]], task_ids: list[str]) -> dict[str, float]:
    """Fixed-effects logistic with task dummies (T1 as reference)."""
    rows = []
    for (y0, n0, y1, n1), tid in zip(cells, task_ids):
        for arm, y, n in ((0, y0, n0), (1, y1, n1)):
            x = [1.0, float(arm)] + [1.0 if tid == t else 0.0 for t in ("T3", "T4", "T6")]
            rows.append((np.array(x), y, n))

    def nll(theta: np.ndarray) -> float:
        total = 0.0
        for x, y, n in rows:
            eta = float(np.dot(theta, x))
            p = float(expit(eta))
            total -= math.log(math.comb(n, y)) + y * math.log(p + 1e-300) + (n - y) * math.log(1 - p + 1e-300)
        return total

    start = np.zeros(1 + 1 + 3)
    r = optimize.minimize(nll, start, method="BFGS")
    x = r.x
    eps = 1e-4
    H = np.zeros((len(x), len(x)))
    f0 = nll(x)
    for i in range(len(x)):
        for j in range(len(x)):
            xi = x.copy(); xi[i] += eps
            xj = x.copy(); xj[j] += eps
            xij = x.copy(); xij[i] += eps; xij[j] += eps
            H[i, j] = (nll(xij) - nll(xi) - nll(xj) + f0) / (eps * eps)
    try:
        se = float(np.sqrt(np.diag(np.linalg.inv(H)))[1])
    except np.linalg.LinAlgError:
        se = float("nan")
    b1 = float(x[1])
    return {"b1": b1, "or": math.exp(b1),
            "lo": math.exp(b1 - 1.96 * se), "hi": math.exp(b1 + 1.96 * se)}



def firth_fixed_logit(cells: list[tuple[int, int, int, int]], task_ids: list[str]) -> dict[str, float]:
    """Firth-penalized fixed-effects logistic (task dummies); finite under separation."""
    rows = []
    for (y0, n0, y1, n1), tid in zip(cells, task_ids):
        for arm, y, n in ((0, y0, n0), (1, y1, n1)):
            x = [1.0, float(arm)] + [1.0 if tid == t else 0.0 for t in ("T3", "T4", "T6")]
            rows.append((np.array(x), y, n))
    X = np.array([x for x, _, _ in rows])

    def pen_nll(theta: np.ndarray) -> float:
        ll = 0.0
        w = np.zeros(len(rows))
        for i, (x, y, n) in enumerate(rows):
            eta = float(np.dot(theta, x))
            p = float(expit(eta))
            ll += (math.log(math.comb(n, y)) + y * math.log(p + 1e-300)
                   + (n - y) * math.log(1 - p + 1e-300))
            w[i] = n * p * (1 - p)
        I = X.T @ (w[:, None] * X)
        sign, logdet = np.linalg.slogdet(I)
        if sign <= 0 or not np.isfinite(logdet):
            return 1e12
        return -(ll + 0.5 * logdet)

    r1 = optimize.minimize(pen_nll, np.zeros(X.shape[1]), method="Nelder-Mead",
                           options={"maxiter": 30000, "xatol": 1e-9, "fatol": 1e-10})
    r2 = optimize.minimize(pen_nll, r1.x, method="BFGS")
    x = r2.x
    eps = 1e-4
    H = np.zeros((len(x), len(x)))
    f0 = pen_nll(x)
    for i in range(len(x)):
        for j in range(len(x)):
            xi = x.copy(); xi[i] += eps
            xj = x.copy(); xj[j] += eps
            xij = x.copy(); xij[i] += eps; xij[j] += eps
            H[i, j] = (pen_nll(xij) - pen_nll(xi) - pen_nll(xj) + f0) / (eps * eps)
    try:
        se = float(np.sqrt(np.diag(np.linalg.inv(H)))[1])
    except np.linalg.LinAlgError:
        se = float("nan")
    b1 = float(x[1])
    return {"b1": b1, "or": math.exp(b1),
            "lo": math.exp(b1 - 1.96 * se) if np.isfinite(se) else float("nan"),
            "hi": math.exp(b1 + 1.96 * se) if np.isfinite(se) else float("nan")}



def cmh_test(cells: list[tuple[int, int, int, int]]) -> tuple[float, float]:
    """Cochran-Mantel-Haenszel test stratified by task (2x2 per task)."""
    num = 0.0
    var = 0.0
    for y0, n0, y1, n1 in cells:
        n = n1 + n0
        num += y1 - n1 * (y1 + y0) / n
        var += (n1 * n0 * (y1 + y0) * (n - y1 - y0)) / (n * n * (n - 1))
    if var <= 0:
        return 0.0, 1.0
    chi2 = num * num / var
    return chi2, float(stats.chi2.sf(chi2, 1))


def mcnemar(b: int, c: int) -> float:
    n = b + c
    if n == 0:
        return 1.0
    tail = sum(math.comb(n, k) for k in range(0, min(b, c) + 1)) / (2 ** n)
    return min(1.0, 2 * tail)


def main() -> int:
    rows = list(csv.DictReader(RESULTS.open()))
    by = {(r["task"], r["arm"], r["replicate"]): r for r in rows}

    lines = ["# doubao 契约有效性实验：分析", ""]
    lines += ["> 单模型复现（`new-provider-2/doubao-seed-evolving$enabled`）；不能外推到模型家族。", ""]

    # Per task/arm pass counts
    lines += ["## 每任务每臂通过数（完整闸门）", "",
              "| 任务 | A0 baseline | A1 contract | A2 contract+repair（最终） |",
              "|---|---:|---:|---:|"]
    cells = []
    for t in TASKS:
        a0 = sum(by[(t, "baseline", str(r))]["final"] == "PASS" for r in range(1, 6))
        a1 = sum(by[(t, "contract", str(r))]["final"] == "PASS" for r in range(1, 6))
        # A2 final pass = A1 passes + repairs that passed (empty when A1 all passed)
        repairs = 0
        if REPAIR.is_file():
            repairs = sum(1 for r in csv.DictReader(REPAIR.open())
                          if r.get("task") == t and r.get("final") == "PASS")
        a2 = a1 + repairs
        cells.append((t, a0, a1))
        lines.append(f"| {t} | {a0}/5 | {a1}/5 | {a2}/5 |")
    a0_total = sum(a0 for _, a0, _ in cells)
    a1_total = sum(a1 for _, _, a1 in cells)
    a2_total = a1_total + sum(1 for r in csv.DictReader(REPAIR.open())
                              if r.get("final") == "PASS") if REPAIR.is_file() else a1_total
    lines.append(f"| **合计** | **{a0_total}/20** | **{a1_total}/20** | **{a2_total}/20** |")
    lines.append("")

    # A0 vs A1 per task
    lines += ["## A0 vs A1：契约单独效应（独立重复，不配对）", "",
              "| 任务 | A0 | A1 | 风险差 (95% CI) | OR (95% CI) | Fisher p |",
              "|---|---:|---:|---|---|---:|"]
    for t, a0, a1 in cells:
        rd, lo, hi = newcombe_rd(a1, 5, a0, 5)
        orv, olo, ohi = hahne_or(a1, 5 - a1, a0, 5 - a0)
        _, p = stats.fisher_exact([[a1, 5 - a1], [a0, 5 - a0]])
        lines.append(f"| {t} | {a0}/5 | {a1}/5 | {rd:+.2f} [{lo:+.2f}, {hi:+.2f}] | "
                     f"{orv:.2f} [{olo:.2f}, {ohi:.2f}] | {p:.3g} |")
    rd, lo, hi = newcombe_rd(a1_total, 20, a0_total, 20)
    orv, olo, ohi = hahne_or(a1_total, 20 - a1_total, a0_total, 20 - a0_total)
    _, p = stats.fisher_exact([[a1_total, 20 - a1_total], [a0_total, 20 - a0_total]])
    lines.append(f"| **合计** | **{a0_total}/20** | **{a1_total}/20** | "
                 f"{rd:+.2f} [{lo:+.2f}, {hi:+.2f}] | {orv:.2f} [{olo:.2f}, {ohi:.2f}] | {p:.3g} |")
    lines.append("")
    lines.append("合计行只作描述：任务组合会支配合计；主分析按任务。")
    lines.append("")

    # Cross-task: complete separation makes the unpenalized MLE non-estimable.
    cells_counts = [(a0, 5, a1, 5) for _, a0, a1 in cells]
    separation = (a1_total == 20)
    lines += ["## 跨任务：混合效应 logistic（任务随机截距）", ""]
    if separation:
        firth = firth_fixed_logit(cells_counts, TASKS)
        chi2, cmh_p = cmh_test(cells_counts)
        lines += [
            "**完全分离**：A1 臂 20/20 全部通过，A0 臂 3/20。未惩罚的固定/随机截距 "
            "logistic 的 MLE 不存在，OR 发散；因此不报告不可解释的有限 OR。",
            "",
            f"- Firth 惩罚固定效应（任务哑变量）作为敏感性：OR ≈ **{firth['or']:.1f}** "
            f"[{firth['lo']:.1f}, {firth['hi']:.1f}]（近似 Wald，仅作方向/量级参考）",
            f"- 任务分层 Cochran-Mantel-Haenszel：χ² = **{chi2:.2f}**，p = **{cmh_p:.3g}**",
            "- 跨任务的主证据是逐任务 Fisher 精确检验、风险差与任务分层 CMH；"
            "混合效应模型在本数据上不可估。",
            "",
            "这不是分析失败，而是“契约臂没有失败”这一结果本身：分离意味着契约效应非常大，"
            "大到常规 logistic 无法给出有限点估计。",
            "",
        ]
    else:
        mixed = mixed_logit(cells_counts)
        fixed = fixed_logit(cells_counts, TASKS)
        lines += [
            "`logit P(pass) = β0 + β1·arm + u_task`，`u_task ~ N(0, σ²)`；30 节点 Gauss-Hermite。", "",
            f"- β1 = **{mixed['b1']:.3f}**，OR = **{mixed['or']:.2f}** "
            f"[{mixed['lo']:.2f}, {mixed['hi']:.2f}]",
            f"- σ（任务随机截距）= **{mixed['sigma']:.3f}**",
            f"- 固定效应敏感性（任务哑变量）：OR = {fixed['or']:.2f} "
            f"[{fixed['lo']:.2f}, {fixed['hi']:.2f}]",
            "",
            "4 个任务、每格 5 个重复；σ 的估计很弱，区间/点估计只作方向性描述。",
            "",
        ]

    # A2
    lines += ["## A1 vs A2：修复增量（同一产物的修复前后）", ""]
    if REPAIR.is_file():
        rep = list(csv.DictReader(REPAIR.open()))
        by_rep = {(r["task"], r["replicate"]): r for r in rep}
        a1_fail = [r for r in rows if r["arm"] == "contract" and r["final"] != "PASS"]
        pairs = []
        for r in a1_fail:
            key = (r["task"], r["replicate"])
            rr = by_rep.get(key)
            pairs.append((r, rr))
        b = sum(1 for _, rr in pairs if rr and rr["final"] == "PASS")
        c = sum(1 for _, rr in pairs if not rr or rr["final"] != "PASS")
        lines += ["| 任务 | A1 失败 | A2 修好 | A2 仍失败 | 修复成功率 (95% CI) |",
                  "|---|---:|---:|---:|---|"]
        for t in TASKS:
            tp = [(r, rr) for r, rr in pairs if r["task"] == t]
            if not tp:
                lines.append(f"| {t} | 0 | 0 | 0 | 无修复单元 |")
                continue
            bb = sum(1 for _, rr in tp if rr and rr["final"] == "PASS")
            cc = len(tp) - bb
            ci = stats.binomtest(bb, len(tp)).proportion_ci(method="exact")
            lines.append(f"| {t} | {len(tp)} | {bb} | {cc} | "
                         f"{bb}/{len(tp)} ({ci.low:.2f}–{ci.high:.2f}) |")
        n = b + c
        ci = stats.binomtest(b, n).proportion_ci(method="exact") if n else None
        p = mcnemar(b, c)
        lines += ["", f"- 汇总：A1 失败 **{n}** 个，A2 修好 **{b}** 个，仍失败 **{c}** 个；"
                  + (f"修复成功率 {b}/{n}（95% CI {ci.low:.2f}–{ci.high:.2f}）；" if ci else "")
                  + f"精确 McNemar/sign p = **{p:.3f}**。",
                  "- 设计限制：A2 只修 A1 失败，`A1 pass → A2 fail` 按设计为 0；因此 McNemar 实际是"
                  "「修复成功 vs 失败」的符号检验，不是完整的 2×2。",
                  ""]
        # final contract+repair pass = A1 passes + A2 passes
        lines += ["### contract+repair 臂的最终通过数（A1 已通过 + A2 修好）", "",
                  "| 任务 | A1 通过 | A1 失败→A2 通过 | 最终 |",
                  "|---|---:|---:|---:|"]
        for t, a0, a1 in cells:
            tp = [(r, rr) for r, rr in pairs if r["task"] == t]
            bb = sum(1 for _, rr in tp if rr and rr["final"] == "PASS")
            lines.append(f"| {t} | {a1} | {bb} | {a1 + bb}/5 |")
        lines.append("")
    else:
        lines += ["`results_repair.csv` 不存在：A2 尚未运行或尚未验证。", ""]

    # Failure families
    lines += ["## 失败族（hidden/probe 检查名频次）", ""]
    for arm in ("baseline", "contract"):
        tally = Counter()
        for r in rows:
            if r["arm"] != arm:
                continue
            for field in ("hidden_fails", "probe_names"):
                for item in (r.get(field) or "").split(";"):
                    item = item.strip()
                    if not item or item == "n/a":
                        continue
                    name = item.split(":", 1)[0].strip()
                    if name:
                        tally[name] += 1
        lines.append(f"### {arm}")
        lines.append("")
        if tally:
            for name, count in tally.most_common(20):
                lines.append(f"- {name}: {count}/20")
        else:
            lines.append("- 无失败项")
        lines.append("")

    # Existing matrix
    lines += ["## 与既有 2 模型矩阵的描述性对照", "",
              "| 任务 | v4-pro A0 / CORE r0 / final | flash A0 / CORE r0 / final | doubao A0 / A1 / A2 |",
              "|---|---|---|---|"]
    for t, a0, a1 in cells:
        vp = EXISTING[t][:3]
        fl = EXISTING[t][3:]
        lines.append(f"| {t} | {vp[0]}/5 / {vp[1]}/5 / {vp[2]}/5 | "
                     f"{fl[0]}/5 / {fl[1]}/5 / {fl[2]}/5 | {a0}/5 / {a1}/5 / 见 A2 |")
    lines += ["", "不同批次、不同日期、不同生成条件；只作描述性对照，不做跨批统计检验。", ""]

    lines += ["## 解释边界", "",
              "- 单模型；不能外推到模型家族。",
              "- 每任务每臂 5 个独立重复；4 个任务的 Fisher p 未做多重比较校正，标为探索性。",
              "- 混合效应模型只有 4 个任务簇；σ 的估计弱，OR 的区间只作方向性描述。",
              "- A2 只修 A1 失败，修复成功率的分母是 A1 失败数，不是 20。",
              "- 训练数据污染无法排除；可见测试故意弱，本实验测的是隐藏义务违反，不是总体能力。",
              ""]

    OUT.write_text("\n".join(lines))
    print("\n".join(lines[:80]))
    print(f"\nwrote {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
