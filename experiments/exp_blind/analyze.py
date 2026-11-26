#!/usr/bin/env python3
"""Run the two blind testers and build per-check matrices.

T4: project reference, 5 CORE-repaired artifacts (known-good), 5 full-contract
    round-0 artifacts (all fail the CORE gate).
T6: project reference, 4 clean baseline artifacts, run4 (P039).

A check is "trusted" for T4 if all five repaired artifacts pass it; for T6 if the
reference passes it. Faulty artifacts failing trusted checks are detections.
Checks failed by every implementation (including the repaired ones) are reported
separately as contract-text/convention mismatches, not artifact faults.
"""
from __future__ import annotations

import csv
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = HERE / "out"
OUT.mkdir(exist_ok=True)


def parse(path):
    res = {}
    for ln in Path(path).read_text(errors="replace").splitlines():
        if ln.startswith("PASS "):
            res[ln[5:].strip()] = ("PASS", "")
        elif ln.startswith("FAIL "):
            body = ln[5:]
            name, _, why = body.partition(": ")
            res[name.strip()] = ("FAIL", why)
    return res


def run_one(task, name, src, outname=None, seed=None):
    outname = outname or name
    binp = f"/tmp/blind_{task}_{name}"
    srcs = [str(HERE / task / "blind_test.c"), str(src)]
    inc = ROOT / ("own_case_concurrency/task" if task == "t4" else "own_case_capability/task")
    build = subprocess.run(["gcc", "-std=c11", "-O2", "-w", f"-I{inc}", *srcs, "-o", binp],
                           capture_output=True, text=True)
    if build.returncode != 0:
        return {"BUILD_FAIL": ("FAIL", build.stderr.strip().splitlines()[-1])}
    cmd = [binp] + ([str(seed)] if seed is not None else [])
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        text = p.stdout + p.stderr
    except subprocess.TimeoutExpired:
        text = "FAIL timeout\n"
    path = OUT / f"{task}_{outname}.txt"
    path.write_text(text)
    return parse(path)


def main():
    t4 = {
        "ref": ROOT / "own_case_concurrency/reference/kernel.c",
        **{f"fixed{r}": ROOT / f"rq6/runs/core/kernel/run{r}/kernel.c" for r in range(1, 6)},
        **{f"r0_{r}": HERE.parent / f"exp_a/t4_round0/run{r}/kernel.c" for r in range(1, 6)},
    }
    t6 = {
        "ref": ROOT / "own_case_capability/reference/capability.c",
        **{f"run{r}": ROOT / f"own_case_capability/runs/run{r}/capability.c" for r in range(1, 6)},
    }
    res4 = {k: run_one("t4", k, v) for k, v in t4.items()}
    res6 = {k: run_one("t6", k, v) for k, v in t6.items()}

    fixed_pass = set.intersection(*[set(n for n, (s, _) in res4[k].items() if s == "PASS")
                                    for k in t4 if k.startswith("fixed")])
    t4_rows = []
    for k, rec in res4.items():
        for name, (status, why) in rec.items():
            t4_rows.append({"impl": k, "check": name, "status": status,
                            "trusted": name in fixed_pass, "why": why})
    with open(HERE / "t4_matrix.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["impl", "check", "status", "trusted", "why"])
        w.writeheader(); w.writerows(t4_rows)

    t6_trusted = set(n for n, (s, _) in res6["ref"].items() if s == "PASS")
    t6_rows = []
    for k, rec in res6.items():
        for name, (status, why) in rec.items():
            t6_rows.append({"impl": k, "check": name, "status": status,
                            "trusted": name in t6_trusted, "why": why})
    with open(HERE / "t6_matrix.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["impl", "check", "status", "trusted", "why"])
        w.writeheader(); w.writerows(t6_rows)

    # T6 seed stability of the P039 detection
    seeds = {}
    for seed in range(1, 11):
        rec = run_one("t6", f"run4_s{seed}", t6["run4"], f"run4_s{seed}", seed=seed)
        seeds[str(seed)] = sorted(n for n, (s, _) in rec.items() if s == "FAIL")

    lines = ["# 盲写普通测试器的结果", ""]
    lines += ["两个测试器由全新上下文的 agent 只凭 `contract.md` + 头文件 + `SPEC.md` 写出，"
              "未见过隐藏套件、产物、变体或任何故障描述。源码 hash："
              "`t4/blind_test.c 6e5e84ae…`、`t6/blind_test.c aa403729…`。", ""]

    lines += ["## T6（capability）：干净的正结果", "",
              "| 实现 | 总检查 | 失败 |", "|---|---|---|"]
    for k in t6:
        rec = res6[k]
        fails = [n for n, (s, _) in rec.items() if s == "FAIL"]
        lines.append(f"| {k} | {len(rec)} | {', '.join(fails) or '无'} |")
    lines += ["", "run4（P039）的失败检查：" +
              "; ".join(f"`{n}`（{res6['run4'][n][1]}）" for n in res6["run4"]
                        if res6["run4"][n][0] == "FAIL") + "。",
              "", "seed 1..10 上 run4 的失败检查集合："]
    for s, fs in seeds.items():
        lines.append(f"- seed {s}: {', '.join(fs) or '（无失败）'}")
    lines += ["", "参考实现与 4 个干净产物全过；run4 在 `permanence_after_destroy` 和随机模型场景上"
              "稳定失败。**结论：盲写测试器在不认识 P039 的情况下检出了它**，B 的 oracle 泄漏威胁"
              "对 T6 基本解除。", ""]

    lines += ["## T4（kernel）：参考实现自身有 bug，且契约文本有歧义", "",
              "| 实现 | 失败检查 |", "|---|---|"]
    for k in t4:
        fails = [n for n, (s, _) in res4[k].items() if s == "FAIL"]
        lines.append(f"| {k} | {', '.join(fails) or '无'} |")
    univ = set.intersection(*[set(n for n, (s, _) in res4[k].items() if s == "FAIL")
                              for k in t4 if k.startswith("fixed")])
    ref_only = set(n for n, (s, _) in res4["ref"].items() if s == "FAIL") - univ
    lines += ["", f"- 5 个 repaired 产物都失败的检查（契约文本/实现惯例不一致，不是产物故障）："
              f"{', '.join(sorted(univ)) or '无'}。",
              f"- 只有参考实现失败、repaired 产物都通过的检查（参考实现的 bug）："
              f"{', '.join(sorted(ref_only)) or '无'}。",
              f"- 5 个 repaired 产物通过、round-0 产物失败的检查（§14 步进上下文措辞不明确，先记为差异，需裁决）："]
    det = {}
    for k in t4:
        if k.startswith("r0_"):
            fails = [n for n, (s, _) in res4[k].items() if s == "FAIL" and n in fixed_pass]
            det[k] = fails
            lines.append(f"  - {k}: {', '.join(fails) or '（无）'}")
    lines += ["", "minimal reproducer for the reference bug: `t4/bcast_repro.c` / `.out`："
              "free-lock broadcast 后 owner 依次是 2,0,1，而契约 §6.10/§6.11 要求 FIFO（0,1,2）。"
              "隐藏套件的 broadcast 场景在 signaller 持有锁时进行，覆盖不到 free-lock 分支。", ""]

    lines += ["## 解读与限制", "",
              "1. T6 是干净的正结果：盲测器只读契约就写出了“销毁/撤销后旧句柄永久不可用”的检查，"
              "并在 run4 上稳定检出 P039。B 的检出不依赖“测试者知道故障”。",
              "2. T4 不能用来支持“盲测器能检出 CORE 的 handoff 故障”：它的 signal/broadcast 检查"
              "与两处契约文本歧义纠缠（§6.10 说 signal 后“转 READY”，所有实现和隐藏套件都用 BLOCKED；"
              "§14 的步进上下文措辞与 create/destroy/join 的实际约定不一致）。因此 round-0 上那些"
              "destroy/slot-reuse 差异只能记为“待裁决差异”，不能算已确认的产物故障。",
              "3. T4 反而产出了两个更硬的发现：(a) **参考实现有 free-lock broadcast 的 FIFO 违规**，"
              "隐藏套件和 41 项探针都没覆盖；(b) 契约文本需要修订，否则盲写测试器无法产出稳定 oracle。",
              "4. 样本量：T4/T6 各一个盲写 agent；结果按案例报告，不外推“盲写测试器平均能检出多少”。",
              "5. 隔离仍是指令级的：盲写 agent 被禁止读取工作目录之外的文件，但没有文件系统权限隔离。", ""]
    (HERE / "results_blind.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines[:40]))


if __name__ == "__main__":
    main()
