#!/usr/bin/env python3
"""P0-1 Qwen4-Max replication verification: freeze repaired impls, re-run the gate, paired analysis.

Gate logic is line-for-line identical to 20261115_p01/p01_verify.py; only paths,
temp binary names and the report text differ.

Baseline gate results are parsed from the logs written by p01_setup.py
(verification/<unit>/baseline/gate/). Repaired impls are read from
workspaces/<unit>/<arm>/, frozen into verification/<unit>/<arm>/, and the same
gate is re-run. Writes results.csv, arm_summary.csv and REPORT.md.
"""

from __future__ import annotations

import csv
import hashlib
import math
import shutil
import subprocess
from pathlib import Path

from scipy.stats import binomtest

ROOT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = ROOT / "experiments/expansion/reruns/p0/20261117_p01_qwen4_r01"
ORIG = ROOT / "experiments/expansion/reruns/p0/20261115_p01"
VER = BATCH / "verification"
WS = BATCH / "workspaces"

TASKS = {
    "allocator": dict(suite=ROOT / "own_case_allocator", header="allocator.h",
                      impl="allocator.c", probe=False, audit=True),
    "syscall": dict(suite=ROOT / "own_case_syscall", header="syscall.h",
                    impl="syscall.c", probe=True, audit=False),
    "concurrency": dict(suite=ROOT / "own_case_concurrency", header="kernel.h",
                        impl="kernel.c", probe=True, audit=False),
    "capability": dict(suite=ROOT / "own_case_capability", header="capability.h",
                       impl="capability.c", probe=True, audit=False),
}
AUDIT = ROOT / "experiments/exp_c/audit/audit.c"
SEEDS = list(range(1, 21))
TIMEOUT = 180
ENV = {"PATH": "/usr/bin:/bin", "ASAN_OPTIONS": "detect_leaks=0",
       "UBSAN_OPTIONS": "halt_on_error=1"}


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd: list[str], timeout: int = TIMEOUT) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                           errors="replace", env=ENV)
        return p.returncode, p.stdout + "\n" + p.stderr
    except subprocess.TimeoutExpired as e:
        out = e.stdout if isinstance(e.stdout, str) else (e.stdout or b"").decode("utf-8", "replace")
        err = e.stderr if isinstance(e.stderr, str) else (e.stderr or b"").decode("utf-8", "replace")
        return 124, out + "\n" + err + "\nTIMEOUT\n"


def fail_names(out: str, prefix: str) -> list[str]:
    return [ln[len(prefix):].split(":")[0].strip()
            for ln in out.splitlines() if ln.startswith(prefix)]


def gate(cfg: dict, src: Path, logdir: Path) -> dict:
    logdir.mkdir(parents=True, exist_ok=True)
    taskdir = cfg["suite"] / "task"
    row = {}
    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                   str(taskdir / "test_visible.c"), str(src), "-o", "/tmp/p01q_vis"])
    (logdir / "visible-build.log").write_text(out)
    if rc == 0:
        rc, out = run(["/tmp/p01q_vis"])
    (logdir / "visible-run.log").write_text(out)
    row["visible_ok"] = rc == 0 and "VISIBLE TESTS PASSED" in out

    rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                   str(cfg["suite"] / "harness/test_hidden.c"), str(src), "-o", "/tmp/p01q_hid"])
    (logdir / "hidden-build.log").write_text(out)
    if rc != 0:
        row.update(hidden_ok=False, hidden_fails=["BUILD_FAIL"], seeds_clean=0,
                   seeds_crash=0, seeds_hang=0, seeds_fail=len(SEEDS))
    else:
        rc, out = run(["/tmp/p01q_hid"])
        (logdir / "hidden-default.log").write_text(out)
        row["hidden_ok"] = rc == 0
        row["hidden_fails"] = fail_names(out, "[FAIL] ")
        clean = crash = hang = fail = 0
        for s in SEEDS:
            rc, _ = run(["/tmp/p01q_hid", str(s)], timeout=60)
            if rc == 0:
                clean += 1
            elif rc == 124:
                hang += 1
            elif rc == 139 or rc < 0:
                crash += 1
            else:
                fail += 1
        (logdir / "hidden-seeds.log").write_text(
            f"clean={clean} crash={crash} hang={hang} fail={fail}\n")
        row.update(seeds_clean=clean, seeds_crash=crash, seeds_hang=hang, seeds_fail=fail)

    if cfg["probe"]:
        rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                       str(cfg["suite"] / "harness/probe_edges.c"), str(src), "-o", "/tmp/p01q_prb"])
        (logdir / "probe-build.log").write_text(out)
        row["probe_fails"] = fail_names(out, "FAIL ") if rc == 0 else ["BUILD_FAIL"]
        if rc == 0:
            rc, out = run(["/tmp/p01q_prb"])
            (logdir / "probe.log").write_text(out)
            row["probe_fails"] = fail_names(out, "FAIL ")
    else:
        row["probe_fails"] = []

    rc, out = run(["gcc", "-std=c11", "-O1", "-g", "-fsanitize=address,undefined",
                   "-fno-sanitize-recover=all", f"-I{taskdir}",
                   str(cfg["suite"] / "harness/test_hidden.c"), str(src), "-o", "/tmp/p01q_asan"])
    (logdir / "asan-build.log").write_text(out)
    if rc == 0:
        rc, out = run(["/tmp/p01q_asan"])
        (logdir / "asan-run.log").write_text(out)
        row["asan_dirty"] = ("AddressSanitizer" in out or "runtime error:" in out
                             or "UndefinedBehaviorSanitizer" in out)
    else:
        row["asan_dirty"] = None

    if cfg["audit"]:
        rc, out = run(["gcc", "-std=c11", "-O1", "-g", f"-I{taskdir}",
                       str(AUDIT), str(src), "-o", "/tmp/p01q_aud"])
        if rc == 0:
            rc, out = run(["/tmp/p01q_aud"])
            (logdir / "audit.log").write_text(out)
            row["audit_fails"] = fail_names(out, "[FAIL] ")
            row["audit_rc"] = rc
        else:
            row["audit_fails"], row["audit_rc"] = ["BUILD_FAIL"], rc
    else:
        row["audit_fails"], row["audit_rc"] = [], 0

    row["final"] = "PASS" if (
        row["visible_ok"] and row["hidden_ok"] and row["seeds_clean"] == len(SEEDS)
        and not row["probe_fails"] and not row["asan_dirty"]
        and not row["audit_fails"] and row["audit_rc"] != 124) else "FAIL"
    return row


def parse_baseline(unit_id: str, cfg: dict) -> dict:
    g = VER / unit_id / "baseline" / "gate"
    row = {}
    out = (g / "visible-run.log").read_text()
    row["visible_ok"] = "VISIBLE TESTS PASSED" in out
    out = (g / "hidden-default.log").read_text()
    row["hidden_ok"] = "ALL" in out and "PASSED" in out
    row["hidden_fails"] = fail_names(out, "[FAIL] ")
    text = (g / "hidden-seeds.log").read_text()
    row["seeds_clean"] = int(text.split("clean=")[1].split()[0])
    row["seeds_crash"] = int(text.split("crash=")[1].split()[0])
    row["seeds_hang"] = int(text.split("hang=")[1].split()[0])
    row["seeds_fail"] = int(text.split("fail=")[1].split()[0])
    if cfg["probe"]:
        row["probe_fails"] = fail_names((g / "probe.log").read_text(), "FAIL ")
    else:
        row["probe_fails"] = []
    row["asan_dirty"] = None
    if (g / "asan-run.log").exists():
        out = (g / "asan-run.log").read_text()
        row["asan_dirty"] = ("AddressSanitizer" in out or "runtime error:" in out
                             or "UndefinedBehaviorSanitizer" in out)
    if cfg["audit"]:
        row["audit_fails"] = fail_names((g / "audit.log").read_text(), "[FAIL] ")
        row["audit_rc"] = 0
    else:
        row["audit_fails"], row["audit_rc"] = [], 0
    row["final"] = "PASS" if (
        row["visible_ok"] and row["hidden_ok"] and row["seeds_clean"] == len(SEEDS)
        and not row["probe_fails"] and not row["asan_dirty"]
        and not row["audit_fails"]) else "FAIL"
    return row


def main() -> None:
    units = []
    with (BATCH / "units.tsv").open() as f:
        reader = csv.DictReader(f, delimiter="\t")
        for r in reader:
            units.append(r)
    rows = []
    for u in units:
        uid = u["unit_id"]
        task = u["task"]
        cfg = TASKS[task]
        base = parse_baseline(uid, cfg)
        for arm in ("r0", "rc"):
            src = WS / uid / arm / cfg["impl"]
            if not src.is_file():
                rows.append({**u, "arm": arm, "status": "missing",
                             "sha256": "", "final": "MISSING"})
                continue
            outdir = VER / uid / arm
            frozen = outdir / cfg["impl"]
            outdir.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, frozen)
            sha = sha256(frozen)
            row = gate(cfg, frozen, outdir / "gate")
            # was the impl actually modified? (no-change = repair did nothing)
            changed = sha != u["sha256"]
            rows.append({**u, "arm": arm, "status": "ok", "sha256": sha,
                         "changed": changed, **row,
                         "baseline_final": base["final"],
                         "hidden_fails": ";".join(row["hidden_fails"]),
                         "probe_fails": ";".join(row["probe_fails"]),
                         "audit_fails": ";".join(row["audit_fails"])})
            print(f"{uid}/{arm}: final={row['final']} changed={changed} "
                  f"hidden_ok={row['hidden_ok']} seeds={row['seeds_clean']} "
                  f"probe={len(row['probe_fails'])} audit={len(row['audit_fails'])} "
                  f"asan_dirty={row['asan_dirty']}")

    fieldnames = ["model", "task", "run", "unit_id", "arm", "status", "changed",
                  "sha256", "visible_ok", "hidden_ok", "hidden_fails", "seeds_clean",
                  "seeds_crash", "seeds_hang", "seeds_fail", "probe_fails",
                  "asan_dirty", "audit_fails", "final", "baseline_final"]
    with (BATCH / "results.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fieldnames, extrasaction="ignore")
        w.writeheader()
        w.writerows(rows)

    # paired analysis: for each unit, r0 final vs rc final
    pairs = {}
    for r in rows:
        pairs.setdefault(r["unit_id"], {})[r["arm"]] = r
    b = c = 0
    pair_rows = []
    for uid, arms in sorted(pairs.items()):
        if "r0" not in arms or "rc" not in arms:
            continue
        r0pass = arms["r0"].get("final") == "PASS"
        rcpass = arms["rc"].get("final") == "PASS"
        if rcpass and not r0pass:
            b += 1
        if r0pass and not rcpass:
            c += 1
        pair_rows.append({"unit": uid, "r0": "PASS" if r0pass else "FAIL",
                          "rc": "PASS" if rcpass else "FAIL"})
    n = len(pair_rows)
    p_mcn = binomtest(b, b + c, 0.5).pvalue if (b + c) else 1.0
    with (BATCH / "pairs.csv").open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["unit", "r0", "rc"])
        w.writeheader()
        w.writerows(pair_rows)

    r0pass = sum(1 for r in rows if r["arm"] == "r0" and r.get("final") == "PASS")
    rcpass = sum(1 for r in rows if r["arm"] == "rc" and r.get("final") == "PASS")
    n_arm = sum(1 for r in rows if r["arm"] == "r0")

    lines = [
        "# P0-1 跨模型复现（Qwen4-Max 修复）：契约在修复阶段的效应（配对：同一基线产物 × 两臂）",
        "",
        f"- 32 个基线失败产物 × 2 臂 = 64 个修复单元；修复模型 Qwen4-Max（qmodel_latest，high 档），单轮。",
        f"- 队列/EVIDENCE/契约/提示词与 20261115_p01 逐字一致（仅修复模型不同）。",
        f"- 修复后闸门 PASS：r0（无契约）{r0pass}/{n_arm}；rc（有契约）{rcpass}/{n_arm}。",
        f"- 配对 McNemar：b={b}（rc 过 / r0 不过），c={c}（r0 过 / rc 不过），精确 p={p_mcn:.4f}。",
        "",
        "## 分任务",
        "",
        "| 任务 | r0 PASS | rc PASS |",
        "|---|---:|---:|",
    ]
    for task in ("allocator", "syscall", "concurrency", "capability"):
        t_r0 = sum(1 for r in rows if r["task"] == task and r["arm"] == "r0" and r.get("final") == "PASS")
        t_rc = sum(1 for r in rows if r["task"] == task and r["arm"] == "rc" and r.get("final") == "PASS")
        t_n = sum(1 for r in rows if r["task"] == task and r["arm"] == "r0")
        lines.append(f"| {task} | {t_r0}/{t_n} | {t_rc}/{t_n} |")
    lines += ["", "## 分模型", "",
              "| 模型 | r0 PASS | rc PASS |",
              "|---|---:|---:|"]
    for model in ("v4pro", "flash"):
        m_r0 = sum(1 for r in rows if r["model"] == model and r["arm"] == "r0" and r.get("final") == "PASS")
        m_rc = sum(1 for r in rows if r["model"] == model and r["arm"] == "rc" and r.get("final") == "PASS")
        m_n = sum(1 for r in rows if r["model"] == model and r["arm"] == "r0")
        lines.append(f"| {model} | {m_r0}/{m_n} | {m_rc}/{m_n} |")
    # cross-batch comparison with the original DeepSeek-Flash repair batch
    orig_pairs = {}
    with (ORIG / "pairs.csv").open() as f:
        for r in csv.DictReader(f):
            orig_pairs[r["unit"]] = r
    ob = oc = 0
    o_r0 = o_rc = 0
    for uid, r in orig_pairs.items():
        r0p, rcp = r["r0"] == "PASS", r["rc"] == "PASS"
        o_r0 += r0p
        o_rc += rcp
        if rcp and not r0p:
            ob += 1
        if r0p and not rcp:
            oc += 1
    o_n = len(orig_pairs)
    p_orig = binomtest(ob, ob + oc, 0.5).pvalue if (ob + oc) else 1.0
    lines += ["", "## 与原批（DeepSeek-Flash 修复）对比", "",
              "| 修复模型 | r0 PASS | rc PASS | b（rc过/r0不过） | c（反向） | 精确 McNemar p |",
              "|---|---:|---:|---:|---:|---:|",
              f"| DeepSeek-Flash（20261115_p01） | {o_r0}/{o_n} | {o_rc}/{o_n} | {ob} | {oc} | {p_orig:.4g} |",
              f"| Qwen4-Max（本批） | {r0pass}/{n_arm} | {rcpass}/{n_arm} | {b} | {c} | {p_mcn:.4g} |",
              "",
              "同一 32 个冻结基线产物、逐字相同的 EVIDENCE/契约/提示词；仅修复模型不同。",
              "跨修复模型的差异为描述性对比（provider/日期/隔离档位不同），不做显著性声明。",
              "", "### 逐产物两批判定（r0/rc）", "",
              "| 单元 | DeepSeek r0/rc | Qwen4 r0/rc |",
              "|---|---|---|"]
    for uid, arms in sorted(pairs.items()):
        if "r0" not in arms or "rc" not in arms:
            continue
        q = f"{arms['r0'].get('final', '?')}/{arms['rc'].get('final', '?')}"
        o = orig_pairs.get(uid)
        os_ = f"{o['r0']}/{o['rc']}" if o else "?"
        lines.append(f"| {uid} | {os_} | {q} |")
    lines += ["", "## 文件", "",
              "- `results.csv`：逐单元基线/修复后闸门明细与 SHA-256",
              "- `pairs.csv`：逐产物两臂最终判定",
              "- `verification/<unit>/baseline/`、`verification/<unit>/<arm>/`：原始闸门日志",
              "- `workspaces/<unit>/<arm>/`：修复工作区（含 EVIDENCE.md；rc 另有 contract.md）",
              ""]
    (BATCH / "REPORT.md").write_text("\n".join(lines))
    print("\n".join(lines))


if __name__ == "__main__":
    main()
